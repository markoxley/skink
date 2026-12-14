// Copyright 2026 Mark Oxley. All rights reserved.
//
// Project: Skink — A self-hosted, statically-typed programming language
//          targeting LLVM IR, designed for systems programming with
//          modern ergonomics and a Go-inspired syntax.
//
// File:    std/runtime/llm_rt.c
// Purpose: Optional in-process llama.cpp backend for std/llm. The shim
//          dynamically loads the pinned llama.cpp b10472 shared library when
//          available and exposes the small stable Skink_llm_* ABI consumed by
//          std/llm.skink. When the optional library is absent, every entry
//          point fails cleanly with a LastError diagnostic instead of making
//          the host program fail to link or start.
// Author:  Mark Oxley
// Created: 2026
//
// SPDX-License-Identifier: MIT
//
// See the LICENSE file in the repository root for the full license text.
//
// Build/runtime contract:
//   * The pinned upstream interface is llama.cpp tag b10472.
//   * No llama.cpp headers, objects, or libraries are needed to build Skink;
//     the ABI structs below mirror the public C API and are static-asserted
//     to the pinned layout.
//   * Set SKINK_LLAMA_CPP_LIB to the full path of libllama when it is not
//     installed in the operating system's shared-library search path.
//   * Set SKINK_LLM_VERBOSE=1 to retain llama.cpp/ggml diagnostics; by
//     default they are silenced because operational errors are reported
//     through Skink_llm_last_error.
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>

#ifdef _WIN32
#include <windows.h>
#else
#include <dlfcn.h>
#endif

extern void *Skink_rc_alloc(int64_t payload_size);

typedef int32_t skink_llama_token;
typedef int32_t skink_llama_pos;
typedef int32_t skink_llama_seq_id;

typedef struct skink_llama_batch {
  int32_t n_tokens;
  skink_llama_token *token;
  float *embd;
  skink_llama_pos *pos;
  int32_t *n_seq_id;
  skink_llama_seq_id **seq_id;
  int8_t *logits;
} skink_llama_batch;

typedef struct skink_llama_model_params {
  void **devices;
  const void *tensor_buft_overrides;
  int32_t n_gpu_layers;
  int32_t split_mode;
  int32_t load_mode;
  int32_t main_gpu;
  const float *tensor_split;
  void *progress_callback;
  void *progress_callback_user_data;
  const void *kv_overrides;
  bool vocab_only;
  bool check_tensors;
  bool use_extra_bufts;
  bool no_host;
  bool no_alloc;
  bool load_mtp;
} skink_llama_model_params;

typedef struct skink_llama_context_params {
  uint32_t n_ctx;
  uint32_t n_batch;
  uint32_t n_ubatch;
  uint32_t n_seq_max;
  uint32_t n_rs_seq;
  uint32_t n_outputs_max;
  uint32_t n_outputs_max_per_seq;
  int32_t n_threads;
  int32_t n_threads_batch;
  int32_t ctx_type;
  int32_t rope_scaling_type;
  int32_t pooling_type;
  int32_t attention_type;
  int32_t flash_attn_type;
  float rope_freq_base;
  float rope_freq_scale;
  float yarn_ext_factor;
  float yarn_attn_factor;
  float yarn_beta_fast;
  float yarn_beta_slow;
  uint32_t yarn_orig_ctx;
  float defrag_thold;
  void *cb_eval;
  void *cb_eval_user_data;
  int32_t type_k;
  int32_t type_v;
  void *abort_callback;
  void *abort_callback_data;
  bool embeddings;
  bool offload_kqv;
  bool no_perf;
  bool op_offload;
  bool swa_full;
  bool kv_unified;
  void *samplers;
  size_t n_samplers;
  void *ctx_other;
} skink_llama_context_params;

// Compile-time ABI guards for the pinned b10472 public structs. These sizes
// are for 64-bit targets, the targets supported by the Skink runtime; if an
// upstream upgrade changes them, this file must be audited rather than
// blindly recompiled.
_Static_assert(sizeof(skink_llama_model_params) == 72, "llama.cpp b10472 model params ABI mismatch");
_Static_assert(sizeof(skink_llama_context_params) == 160, "llama.cpp b10472 context params ABI mismatch");
_Static_assert(sizeof(skink_llama_batch) == 56, "llama.cpp b10472 batch ABI mismatch");

typedef void (*llama_backend_init_fn)(void);
typedef void (*ggml_backend_load_all_from_path_fn)(const char *);
typedef void (*skink_llama_log_callback_fn)(int level, const char *text, void *user_data);
typedef void (*llama_log_set_fn)(skink_llama_log_callback_fn callback, void *user_data);
typedef void (*llama_backend_free_fn)(void);
typedef skink_llama_model_params (*llama_model_default_params_fn)(void);
typedef skink_llama_context_params (*llama_context_default_params_fn)(void);
typedef void *(*llama_model_load_from_file_fn)(const char *, skink_llama_model_params);
typedef void (*llama_model_free_fn)(void *);
typedef void *(*llama_init_from_model_fn)(void *, skink_llama_context_params);
typedef void (*llama_free_fn)(void *);
typedef const void *(*llama_model_get_vocab_fn)(void *);
typedef int32_t (*llama_vocab_n_tokens_fn)(const void *);
typedef bool (*llama_vocab_is_eog_fn)(const void *, skink_llama_token);
typedef int32_t (*llama_tokenize_fn)(const void *, const char *, int32_t, skink_llama_token *, int32_t, bool, bool);
typedef int32_t (*llama_detokenize_fn)(const void *, const skink_llama_token *, int32_t, char *, int32_t, bool, bool);
typedef skink_llama_batch (*llama_batch_get_one_fn)(skink_llama_token *, int32_t);
typedef int32_t (*llama_decode_fn)(void *, skink_llama_batch);
typedef float *(*llama_get_logits_ith_fn)(void *, int32_t);
typedef float *(*llama_get_embeddings_ith_fn)(void *, int32_t);
typedef int32_t (*llama_model_n_embd_fn)(const void *);
typedef void *(*llama_get_memory_fn)(const void *);
typedef void (*llama_memory_clear_fn)(void *, bool);
typedef uint32_t (*llama_n_ctx_fn)(const void *);
typedef void (*ggml_log_set_fn)(skink_llama_log_callback_fn callback, void *user_data);

typedef struct LlamaApi {
  llama_backend_init_fn backend_init;
  llama_backend_free_fn backend_free;
  llama_model_default_params_fn model_default_params;
  llama_context_default_params_fn context_default_params;
  llama_model_load_from_file_fn model_load_from_file;
  llama_model_free_fn model_free;
  llama_init_from_model_fn init_from_model;
  llama_free_fn free_ctx;
  llama_model_get_vocab_fn model_get_vocab;
  llama_vocab_n_tokens_fn vocab_n_tokens;
  llama_vocab_is_eog_fn vocab_is_eog;
  llama_tokenize_fn tokenize;
  llama_detokenize_fn detokenize;
  llama_batch_get_one_fn batch_get_one;
  llama_decode_fn decode;
  llama_get_logits_ith_fn get_logits_ith;
  llama_get_embeddings_ith_fn get_embeddings_ith;
  llama_model_n_embd_fn model_n_embd;
  llama_get_memory_fn get_memory;
  llama_memory_clear_fn memory_clear;
  llama_n_ctx_fn n_ctx;
  llama_log_set_fn log_set;
} LlamaApi;

typedef struct SkinkLlamaModel {
  void *model;
  void *ctx;
  const void *vocab;
  uint32_t n_ctx;
  int n_embd;
  pthread_mutex_t mu;
  float *embedding_buf;
  int embedding_cap;
} SkinkLlamaModel;

static void *llama_lib = NULL;
static void *ggml_lib = NULL;
static LlamaApi llama;
static int llama_load_attempted = 0;
static int llama_available = 0;
static pthread_mutex_t llama_loader_mu = PTHREAD_MUTEX_INITIALIZER;
static ggml_log_set_fn ggml_log_set_fn_ptr = NULL;
static _Thread_local char llm_err[640] = "llm backend not available";


// llm_quiet_log deliberately discards llama.cpp/ggml diagnostics unless the
// user opts into them with SKINK_LLM_VERBOSE=1. The C API reports operational
// failures through last_error; library progress chatter would otherwise be
// unexpected stderr noise in every host application.
static void llm_quiet_log(int level, const char *text, void *user_data) {
  (void)level;
  (void)text;
  (void)user_data;
}

static void llm_set_error(const char *msg) {
  snprintf(llm_err, sizeof(llm_err), "%s", msg ? msg : "llm backend error");
}

static void llm_set_error2(const char *prefix, const char *detail) {
  snprintf(llm_err, sizeof(llm_err), "%s%s", prefix ? prefix : "llm backend error", detail ? detail : "");
}

static char *llm_rc_string(const char *s, size_t len) {
  char *out = (char *)Skink_rc_alloc((int64_t)len + 1);
  if (!out) return NULL;
  if (len) memcpy(out, s, len);
  out[len] = 0;
  return out;
}

static char *llm_rc_cstr(const char *s) {
  if (!s) s = "";
  return llm_rc_string(s, strlen(s));
}

static void *llm_dyn_open(const char *path) {
#ifdef _WIN32
  return (void *)LoadLibraryA(path);
#else
  return dlopen(path, RTLD_NOW | RTLD_LOCAL);
#endif
}

static void *llm_dyn_sym(void *lib, const char *name) {
#ifdef _WIN32
  return (void *)GetProcAddress((HMODULE)lib, name);
#else
  return dlsym(lib, name);
#endif
}

static const char *llm_dyn_error(void) {
#ifdef _WIN32
  static _Thread_local char buf[256];
  DWORD err = GetLastError();
  snprintf(buf, sizeof(buf), "LoadLibrary/GetProcAddress failed (%lu)", (unsigned long)err);
  return buf;
#else
  const char *e = dlerror();
  return e ? e : "unknown dynamic loader error";
#endif
}

#define LLM_RESOLVE(field, type, sym) do { \
  llama.field = (type)llm_dyn_sym(llama_lib, sym); \
  if (!llama.field) { llm_set_error2("llama.cpp symbol missing: ", sym); return 0; } \
} while (0)

static int llama_resolve_symbols(void) {
  LLM_RESOLVE(backend_init, llama_backend_init_fn, "llama_backend_init");
  LLM_RESOLVE(backend_free, llama_backend_free_fn, "llama_backend_free");
  LLM_RESOLVE(model_default_params, llama_model_default_params_fn, "llama_model_default_params");
  LLM_RESOLVE(context_default_params, llama_context_default_params_fn, "llama_context_default_params");
  LLM_RESOLVE(model_load_from_file, llama_model_load_from_file_fn, "llama_model_load_from_file");
  LLM_RESOLVE(model_free, llama_model_free_fn, "llama_model_free");
  LLM_RESOLVE(init_from_model, llama_init_from_model_fn, "llama_init_from_model");
  LLM_RESOLVE(free_ctx, llama_free_fn, "llama_free");
  LLM_RESOLVE(model_get_vocab, llama_model_get_vocab_fn, "llama_model_get_vocab");
  LLM_RESOLVE(vocab_n_tokens, llama_vocab_n_tokens_fn, "llama_vocab_n_tokens");
  LLM_RESOLVE(vocab_is_eog, llama_vocab_is_eog_fn, "llama_vocab_is_eog");
  LLM_RESOLVE(tokenize, llama_tokenize_fn, "llama_tokenize");
  LLM_RESOLVE(detokenize, llama_detokenize_fn, "llama_detokenize");
  LLM_RESOLVE(batch_get_one, llama_batch_get_one_fn, "llama_batch_get_one");
  LLM_RESOLVE(decode, llama_decode_fn, "llama_decode");
  LLM_RESOLVE(get_logits_ith, llama_get_logits_ith_fn, "llama_get_logits_ith");
  LLM_RESOLVE(get_embeddings_ith, llama_get_embeddings_ith_fn, "llama_get_embeddings_ith");
  LLM_RESOLVE(model_n_embd, llama_model_n_embd_fn, "llama_model_n_embd");
  LLM_RESOLVE(get_memory, llama_get_memory_fn, "llama_get_memory");
  LLM_RESOLVE(memory_clear, llama_memory_clear_fn, "llama_memory_clear");
  LLM_RESOLVE(n_ctx, llama_n_ctx_fn, "llama_n_ctx");
  // Optional in b10472 but present throughout the supported release line.
  llama.log_set = (llama_log_set_fn)llm_dyn_sym(llama_lib, "llama_log_set");
  return 1;
}

static int llama_ensure_loaded(void) {
  pthread_mutex_lock(&llama_loader_mu);
  if (llama_load_attempted) {
    int ok = llama_available;
    pthread_mutex_unlock(&llama_loader_mu);
    return ok;
  }
  /* Failure is cached for the process lifetime: retrying dlopen of a
     missing/broken library every call is pure cost, and the failure
     reasons (missing file, missing symbols) do not heal in-process. The
     first failure's error message is the sticky one. */
  llama_load_attempted = 1;
  const char *env = getenv("SKINK_LLAMA_CPP_LIB");
#ifdef _WIN32
  const char *candidates[] = {env, "libllama.dll", "llama.dll", NULL, NULL};
#elif defined(__APPLE__)
  const char *candidates[] = {env, "libllama.0.dylib", "libllama.dylib", NULL, NULL};
#else
  const char *candidates[] = {env, "libllama.so.0", "libllama.so", NULL, NULL};
#endif
  const int env_set = (env && *env);
  for (int i = 0; i < 3; i++) {
    const char *path = candidates[i];
    if (!path || !*path) continue;
    llama_lib = llm_dyn_open(path);
    if (llama_lib) break;
    if (i == 0) {
      llm_set_error2("unable to load llama.cpp library: ", llm_dyn_error());
    }
    /* An explicit SKINK_LLAMA_CPP_LIB is a directive, not a hint: when it
       fails, falling through to the default library names would either
       load a DIFFERENT build than the operator configured or mask the
       real error (review 2026-12-14 llama follow-up). Fail fast instead. */
    if (env_set) break;
  }
  if (!llama_lib) {
    if (!env_set) {
      llm_set_error("llama.cpp library not found; install the optional b10472 shared library or set SKINK_LLAMA_CPP_LIB");
    }
    pthread_mutex_unlock(&llama_loader_mu);
    return 0;
  }
  memset(&llama, 0, sizeof(llama));
  if (!llama_resolve_symbols()) {
    pthread_mutex_unlock(&llama_loader_mu);
    return 0;
  }
  // b10472 builds CPU backends as separate ggml shared modules. llama_backend_init
  // asks ggml to discover them, but discovery relative to the embedding
  // executable usually finds none. Load libggml explicitly and point its
  // backend discovery at the directory containing libllama.
  char ggml_path[1024];
  ggml_path[0] = 0;
  const char *loaded_path = NULL;
  if (env && *env) loaded_path = env;
  if (loaded_path) {
#ifdef _WIN32
    const char *slash1 = strrchr(loaded_path, '/');
    const char *slash2 = strrchr(loaded_path, '\\');
    const char *slash = slash1;
    if (slash2 && (!slash || slash2 > slash)) slash = slash2;
    const char *ggml_name = "\\libggml.dll";
#elif defined(__APPLE__)
    const char *slash = strrchr(loaded_path, '/');
    const char *ggml_name = "/libggml.dylib";
#else
    const char *slash = strrchr(loaded_path, '/');
    const char *ggml_name = "/libggml.so.0";
#endif
    if (slash) {
      size_t dirlen = (size_t)(slash - loaded_path);
      if (dirlen + strlen(ggml_name) + 1 < sizeof(ggml_path)) {
        memcpy(ggml_path, loaded_path, dirlen);
        strcpy(ggml_path + dirlen, ggml_name);
        ggml_lib = llm_dyn_open(ggml_path);
      }
    }
  }
  if (!ggml_lib) {
#ifdef _WIN32
    ggml_lib = llm_dyn_open("libggml.dll");
#elif defined(__APPLE__)
    ggml_lib = llm_dyn_open("libggml.dylib");
#else
    ggml_lib = llm_dyn_open("libggml.so.0");
#endif
  }
  if (ggml_lib) {
    ggml_log_set_fn_ptr = (ggml_log_set_fn)llm_dyn_sym(ggml_lib, "ggml_log_set");
  }
  const char *verbose = getenv("SKINK_LLM_VERBOSE");
  if (!verbose || !*verbose || verbose[0] == '0') {
    if (llama.log_set) llama.log_set(llm_quiet_log, NULL);
    if (ggml_log_set_fn_ptr) ggml_log_set_fn_ptr(llm_quiet_log, NULL);
  }
  llama.backend_init();
  if (ggml_lib) {
    ggml_backend_load_all_from_path_fn load_all =
      (ggml_backend_load_all_from_path_fn)llm_dyn_sym(ggml_lib, "ggml_backend_load_all_from_path");
    if (load_all && ggml_path[0]) {
#ifdef _WIN32
      char *end1 = strrchr(ggml_path, '/');
      char *end2 = strrchr(ggml_path, '\\');
      char *end = end1;
      if (end2 && (!end || end2 > end)) end = end2;
#else
      char *end = strrchr(ggml_path, '/');
#endif
      if (end) *end = 0;
      load_all(ggml_path);
    }
  }
  llama_available = 1;
  pthread_mutex_unlock(&llama_loader_mu);
  return 1;
}

// Skink_llm_load_model loads a GGUF model and creates an inference context.
// It returns 0 on failure; Skink_llm_last_error contains the reason.
int64_t Skink_llm_load_model(const char *path, int n_ctx) {
  if (!path || !*path) {
    llm_set_error("llm load model failed: empty model path");
    return 0;
  }
  if (!llama_ensure_loaded()) {
    return 0;
  }
  skink_llama_model_params mp = llama.model_default_params();
  void *model = llama.model_load_from_file(path, mp);
  if (!model) {
    llm_set_error2("llama.cpp failed to load GGUF model: ", path);
    return 0;
  }
  skink_llama_context_params cp = llama.context_default_params();
  if (n_ctx > 0) {
    cp.n_ctx = (uint32_t)n_ctx;
    uint32_t batch = (uint32_t)(n_ctx < 512 ? n_ctx : 512);
    cp.n_batch = batch;
    cp.n_ubatch = batch;
  }
  cp.embeddings = true;
  void *ctx = llama.init_from_model(model, cp);
  if (!ctx) {
    llama.model_free(model);
    llm_set_error("llama.cpp failed to create an inference context");
    return 0;
  }
  SkinkLlamaModel *sm = (SkinkLlamaModel *)calloc(1, sizeof(SkinkLlamaModel));
  if (!sm) {
    llama.free_ctx(ctx);
    llama.model_free(model);
    llm_set_error("out of memory allocating llm model handle");
    return 0;
  }
  sm->model = model;
  sm->ctx = ctx;
  sm->vocab = llama.model_get_vocab(model);
  sm->n_ctx = llama.n_ctx(ctx);
  sm->n_embd = llama.model_n_embd(model);
  if (pthread_mutex_init(&sm->mu, NULL) != 0) {
    llama.free_ctx(ctx);
    llama.model_free(model);
    free(sm);
    llm_set_error("failed to initialize llm model lock");
    return 0;
  }
  llm_set_error("");
  return (int64_t)(intptr_t)sm;
}

static SkinkLlamaModel *llm_handle(int64_t handle) {
  return (SkinkLlamaModel *)(intptr_t)handle;
}

static int llm_tokenize_text(SkinkLlamaModel *sm, const char *text, skink_llama_token **out) {
  *out = NULL;
  int len = (int)strlen(text);
  int n = llama.tokenize(sm->vocab, text, len, NULL, 0, true, false);
  if (n < 0) n = -n;
  if (n <= 0) {
    llm_set_error("llama.cpp tokenization produced no tokens");
    return 0;
  }
  skink_llama_token *tokens = (skink_llama_token *)malloc((size_t)n * sizeof(skink_llama_token));
  if (!tokens) {
    llm_set_error("out of memory tokenizing llm input");
    return 0;
  }
  int got = llama.tokenize(sm->vocab, text, len, tokens, n, true, false);
  if (got < 0) {
    free(tokens);
    llm_set_error("llama.cpp tokenization failed");
    return 0;
  }
  *out = tokens;
  return got;
}

static int llm_decode_tokens(SkinkLlamaModel *sm, skink_llama_token *tokens, int n) {
  int pos = 0;
  int batch_max = 512;
  while (pos < n) {
    int chunk = n - pos;
    if (chunk > batch_max) chunk = batch_max;
    skink_llama_batch batch = llama.batch_get_one(tokens + pos, chunk);
    int rc = llama.decode(sm->ctx, batch);
    if (rc != 0) return rc;
    pos += chunk;
  }
  return 0;
}

// Skink_llm_generate performs deterministic greedy generation and returns an
// RC-managed Skink string. The returned text contains at most max_tokens
// tokens, possibly fewer when an end-of-generation token is selected first.
char *Skink_llm_generate(int64_t handle, const char *prompt, int max_tokens) {
  SkinkLlamaModel *sm = llm_handle(handle);
  if (!sm || !sm->ctx || !prompt) {
    llm_set_error("llm generate called with an invalid model handle");
    return llm_rc_cstr("");
  }
  if (max_tokens < 0) max_tokens = 0;
  pthread_mutex_lock(&sm->mu);
  void *mem = llama.get_memory(sm->ctx);
  if (mem) llama.memory_clear(mem, true);
  skink_llama_token *prompt_tokens = NULL;
  int n_prompt = llm_tokenize_text(sm, prompt, &prompt_tokens);
  if (n_prompt <= 0) {
    pthread_mutex_unlock(&sm->mu);
    return llm_rc_cstr("");
  }
  if ((int64_t)n_prompt + (int64_t)max_tokens > (int64_t)sm->n_ctx) {
    free(prompt_tokens);
    pthread_mutex_unlock(&sm->mu);
    llm_set_error("prompt plus max_tokens exceeds the model context size");
    return llm_rc_cstr("");
  }
  int drc = llm_decode_tokens(sm, prompt_tokens, n_prompt);
  free(prompt_tokens);
  if (drc != 0) {
    pthread_mutex_unlock(&sm->mu);
    llm_set_error("llama.cpp prompt decode failed");
    return llm_rc_cstr("");
  }
  int vocab_n = llama.vocab_n_tokens(sm->vocab);
  if (vocab_n <= 0) {
    pthread_mutex_unlock(&sm->mu);
    llm_set_error("llama.cpp model has an empty vocabulary");
    return llm_rc_cstr("");
  }
  skink_llama_token *out_tokens = NULL;
  if (max_tokens > 0) {
    out_tokens = (skink_llama_token *)malloc((size_t)max_tokens * sizeof(skink_llama_token));
    if (!out_tokens) {
      pthread_mutex_unlock(&sm->mu);
      llm_set_error("out of memory generating llm output");
      return llm_rc_cstr("");
    }
  }
  int n_out = 0;
  int gen_failed = 0;
  for (int step = 0; step < max_tokens; step++) {
    float *logits = llama.get_logits_ith(sm->ctx, -1);
    if (!logits) {
      llm_set_error("llama.cpp returned no logits during generation");
      gen_failed = 1;
      break;
    }
    int best = 0;
    float bestv = logits[0];
    for (int i = 1; i < vocab_n; i++) {
      if (logits[i] > bestv) {
        bestv = logits[i];
        best = i;
      }
    }
    if (llama.vocab_is_eog(sm->vocab, (skink_llama_token)best)) break;
    out_tokens[n_out++] = (skink_llama_token)best;
    skink_llama_batch one = llama.batch_get_one(&out_tokens[n_out - 1], 1);
    int rc = llama.decode(sm->ctx, one);
    if (rc != 0) {
      llm_set_error("llama.cpp generation decode failed");
      gen_failed = 1;
      break;
    }
  }
  char *result = NULL;
  if (!gen_failed && n_out > 0) {
    int need = llama.detokenize(sm->vocab, out_tokens, n_out, NULL, 0, true, false);
    if (need < 0) need = -need;
    if (need > 0) {
      char *buf = (char *)malloc((size_t)need + 1);
      if (buf) {
        int wrote = llama.detokenize(sm->vocab, out_tokens, n_out, buf, need, true, false);
        if (wrote < 0) wrote = -wrote;
        if (wrote > need) wrote = need;
        buf[wrote] = 0;
        result = llm_rc_string(buf, (size_t)wrote);
        free(buf);
      } else {
        llm_set_error("out of memory detokenizing llm output");
        gen_failed = 1;
      }
    } else if (n_out > 0) {
      llm_set_error("llama.cpp detokenization failed");
      gen_failed = 1;
    }
  }
  free(out_tokens);
  pthread_mutex_unlock(&sm->mu);
  if (gen_failed) {
    return llm_rc_cstr("");
  }
  if (!result) result = llm_rc_cstr("");
  llm_set_error("");
  return result;
}

// Skink_llm_embeddings copies the final hidden/embedding vector into reusable
// per-model storage and returns it with its element count in outLen. The
// pointer is owned by the model handle and remains valid until the next
// embedding call on that handle or until the handle is freed.
float *Skink_llm_embeddings(int64_t handle, const char *text, int *outLen) {
  if (outLen) *outLen = 0;
  SkinkLlamaModel *sm = llm_handle(handle);
  if (!sm || !sm->ctx || !text || !outLen) {
    llm_set_error("llm embeddings called with an invalid model handle");
    return NULL;
  }
  pthread_mutex_lock(&sm->mu);
  void *mem = llama.get_memory(sm->ctx);
  if (mem) llama.memory_clear(mem, true);
  skink_llama_token *tokens = NULL;
  int n_tokens = llm_tokenize_text(sm, text, &tokens);
  if (n_tokens <= 0) {
    pthread_mutex_unlock(&sm->mu);
    return NULL;
  }
  if ((uint32_t)n_tokens > sm->n_ctx) {
    free(tokens);
    pthread_mutex_unlock(&sm->mu);
    llm_set_error("embedding input exceeds the model context size");
    return NULL;
  }
  int drc = llm_decode_tokens(sm, tokens, n_tokens);
  free(tokens);
  if (drc != 0) {
    pthread_mutex_unlock(&sm->mu);
    llm_set_error("llama.cpp embedding decode failed");
    return NULL;
  }
  float *emb = llama.get_embeddings_ith(sm->ctx, -1);
  if (!emb || sm->n_embd <= 0) {
    pthread_mutex_unlock(&sm->mu);
    llm_set_error("llama.cpp returned no embedding vector");
    return NULL;
  }
  if (sm->embedding_cap < sm->n_embd) {
    float *nb = (float *)realloc(sm->embedding_buf, (size_t)sm->n_embd * sizeof(float));
    if (!nb) {
      pthread_mutex_unlock(&sm->mu);
      llm_set_error("out of memory copying llm embedding vector");
      return NULL;
    }
    sm->embedding_buf = nb;
    sm->embedding_cap = sm->n_embd;
  }
  memcpy(sm->embedding_buf, emb, (size_t)sm->n_embd * sizeof(float));
  *outLen = sm->n_embd;
  pthread_mutex_unlock(&sm->mu);
  llm_set_error("");
  return sm->embedding_buf;
}

// Skink_llm_free destroys the inference context, model, and per-handle buffers.
void Skink_llm_free(int64_t handle) {
  SkinkLlamaModel *sm = llm_handle(handle);
  if (!sm) return;
  pthread_mutex_lock(&sm->mu);
  void *ctx = sm->ctx;
  void *model = sm->model;
  sm->ctx = NULL;
  sm->model = NULL;
  pthread_mutex_unlock(&sm->mu);
  pthread_mutex_destroy(&sm->mu);
  if (llama_available) {
    if (ctx) llama.free_ctx(ctx);
    if (model) llama.model_free(model);
  }
  free(sm->embedding_buf);
  free(sm);
}

// Skink_llm_last_error returns a newly allocated RC-managed copy of the
// calling thread's most recent backend diagnostic.
char *Skink_llm_last_error(void) {
  return llm_rc_cstr(llm_err);
}
