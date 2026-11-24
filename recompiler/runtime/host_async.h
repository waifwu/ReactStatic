/* Calls that suspend the wasm stack (browser build).
 *
 * MBR_ASYNC_JS(ret, name, (params), { async JavaScript body }) defines a C-callable
 * function whose body may `await`. To the C caller it is an ordinary blocking call.
 *
 *   Asyncify (-DMBR_ASYNCIFY, linked with -sASYNCIFY): Emscripten's EM_ASYNC_JS. Binaryen
 *     rewrites every function that can be on the stack at such a call so that the stack
 *     can be unwound into a buffer and rewound later.
 *   JSPI (default): the body runs as an async function and returns its promise. The host
 *     page wraps exactly these imports in WebAssembly.Suspending when it instantiates the
 *     module (web/lib/jspi.js finds them by the mbrSuspend marker) and calls the entry
 *     points through WebAssembly.promising, so the engine parks the wasm stack until the
 *     promise settles. Nothing in the wasm is transformed, and nothing here depends on the
 *     Emscripten version's own JSPI support.
 */
#pragma once
#include <emscripten.h>

#if defined(MBR_ASYNCIFY)
#define MBR_ASYNC_JS EM_ASYNC_JS
#else
#define MBR_ASYNC_JS(ret, name, params, ...) \
    EM_JS(ret, name, params, { return Module.mbrSuspend(async () => __VA_ARGS__); })
#endif
