; Copyright 2026 Mark Oxley. All rights reserved.
;
; Project: Skink — A self-hosted, statically-typed programming language
;          targeting LLVM IR, designed for systems programming with
;          modern ergonomics and a Go-inspired syntax.
;
; File:    std/runtime/template_bridge.ll
; Purpose: Template dispatch bridge functions The stage0 compiler emits direct calls to @Read and @Write for template method dispat...
; Author:  Mark Oxley
; Created: 2026
;
; SPDX-License-Identifier: MIT
;
; See the LICENSE file in the repository root for the full license text.

; Template dispatch bridge functions
; The stage0 compiler emits direct calls to @Read and @Write for template
; method dispatch. These bridge functions forward to the concrete
; buf.Buffer implementations. They are declared weak so they don't cause
; link errors when the program doesn't import buf.

declare extern_weak i32 @buf.Buffer.Read(i8*, i8*, i32)
declare extern_weak i32 @buf.Buffer.Write(i8*, i8*, i32)

define weak i32 @Read(i8* %self, i8* %buf, i32 %len) {
  %r = call i32 @buf.Buffer.Read(i8* %self, i8* %buf, i32 %len)
  ret i32 %r
}

define weak i32 @Write(i8* %self, i8* %buf, i32 %len) {
  %r = call i32 @buf.Buffer.Write(i8* %self, i8* %buf, i32 %len)
  ret i32 %r
}
