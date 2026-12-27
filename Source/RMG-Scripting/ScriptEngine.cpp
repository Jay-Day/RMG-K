/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 *  Copyright (C) 2020-2025 Rosalie Wanders <rosalie@mailbox.org>
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License version 3.
 *  You should have received a copy of the GNU General Public License
 *  along with this program. If not, see <https://www.gnu.org/licenses/>.
 */
#include "ScriptEngine.hpp"
#include "ScriptManager.hpp"
#include "MemoryModule.hpp"
#include "EventModule.hpp"
#include "InputModule.hpp"
#include "NetworkModule.hpp"
#include "NetplayModule.hpp"
#include "../RMG-Core/Emulation.hpp"

#include <quickjs.h>
#include <quickjs-libc.h>

#include <filesystem>
#include <iostream>
#include <fstream>
#include <sstream>

ScriptEngine* GetEngineFromContext(JSContext* ctx)
{
    return static_cast<ScriptEngine*>(JS_GetContextOpaque(ctx));
}

// ─── print / console.log ─────────────────────────────────────────────────────

static std::string ArgsToString(JSContext* ctx, int argc, JSValue* argv)
{
    std::string line;
    for (int i = 0; i < argc; i++) {
        if (i > 0) line += ' ';
        // JS_ToString before ToCString to ensure ropes are linearised first.
        JSValue str = JS_ToString(ctx, argv[i]);
        if (!JS_IsException(str)) {
            const char* s = JS_ToCString(ctx, str);
            if (s) { line += s; JS_FreeCString(ctx, s); }
            JS_FreeValue(ctx, str);
        } else {
            JS_FreeValue(ctx, JS_GetException(ctx));
        }
    }
    return line;
}

static JSValue JS_Print(JSContext* ctx, JSValue, int argc, JSValue* argv)
{
    std::string line = ArgsToString(ctx, argc, argv);
    ScriptEngine* engine = GetEngineFromContext(ctx);
    if (engine) engine->EmitOutput(line);
    else        std::cerr << line << '\n';
    return JS_UNDEFINED;
}

static JSValue JS_ConsoleLog(JSContext* ctx, JSValue, int argc, JSValue* argv)
{
    return JS_Print(ctx, JS_UNDEFINED, argc, argv);
}


// ─── ScriptEngine ────────────────────────────────────────────────────────────

ScriptEngine::ScriptEngine() = default;
ScriptEngine::~ScriptEngine()
{
    // nothing else holds a reference any more
    Shutdown();
}

bool ScriptEngine::Initialize()
{
    if (m_running) return true;

    m_rt  = JS_NewRuntime();
    m_ctx = JS_NewContext(m_rt);
    if (!m_rt || !m_ctx) {
        std::cerr << "ScriptEngine: failed to create JS runtime/context\n";
        return false;
    }

    JS_SetContextOpaque(m_ctx, this);
    JS_SetInterruptHandler(m_rt, &ScriptEngine::InterruptHandler, this);

    // Register quickjs-libc std/os modules and their module loader.
    js_std_init_handlers(m_rt);
    js_init_module_std(m_ctx, "std");
    js_init_module_os(m_ctx, "os");
    JS_SetModuleLoaderFunc2(m_rt, nullptr, js_module_loader,
                             js_module_check_attributes, nullptr);

    // Expose std and os as globals so scripts don't need import syntax.
    // Evaluated as a module so the import resolves, then stored on globalThis.
    {
        const char* bootstrap =
            "import * as _std from 'std';\n"
            "import * as _os  from 'os';\n"
            "globalThis.std = _std;\n"
            "globalThis.os  = _os;\n";
        JSValue p = JS_Eval(m_ctx, bootstrap, strlen(bootstrap),
                            "<bootstrap>", JS_EVAL_TYPE_MODULE);
        if (!JS_IsException(p))
            js_std_loop(m_ctx); // run event loop until module resolves
        else
            JS_FreeValue(m_ctx, JS_GetException(m_ctx));
        JS_FreeValue(m_ctx, p);
    }

    // Our print / console.log override (routes to the UI output panel).
    JSValue global = JS_GetGlobalObject(m_ctx);
    JS_SetPropertyStr(m_ctx, global, "print",
        JS_NewCFunction(m_ctx, JS_Print, "print", 1));

    JSValue console = JS_NewObject(m_ctx);
    JS_SetPropertyStr(m_ctx, console, "log",   JS_NewCFunction(m_ctx, JS_ConsoleLog, "log",   1));
    JS_SetPropertyStr(m_ctx, console, "warn",  JS_NewCFunction(m_ctx, JS_ConsoleLog, "warn",  1));
    JS_SetPropertyStr(m_ctx, console, "error", JS_NewCFunction(m_ctx, JS_ConsoleLog, "error", 1));
    JS_SetPropertyStr(m_ctx, global, "console", console);
    JS_FreeValue(m_ctx, global);

    RMGScript::RegisterMemoryModule(m_ctx);
    RMGScript::RegisterEventModule(m_ctx);
    RMGScript::RegisterInputModule(m_ctx);
    RMGScript::RegisterNetworkModule(m_ctx);
    RMGScript::RegisterNetplayModule(m_ctx);

    m_running = true;
    return true;
}

bool ScriptEngine::LoadScript(const std::string& filepath)
{
    if (!m_ctx) return false;

    // the path is UTF-8, which a narrow string isn't taken as on Windows
    const std::filesystem::path path(std::u8string(filepath.begin(), filepath.end()));
    std::ifstream file(path, std::ios::binary);
    if (!file) { EmitOutput("Failed to open: " + filepath); return false; }
    std::ostringstream ss; ss << file.rdbuf();
    std::string src = ss.str();

    JsLock lock(*this);
    if (!m_ctx) return false;
    // Re-anchor the stack limit to the current (UI) thread before evaluating.
    JS_UpdateStackTop(m_rt);

    JSValue result = JS_Eval(m_ctx, src.c_str(), src.size(),
                             filepath.c_str(), JS_EVAL_TYPE_GLOBAL);
    bool ok = !JS_IsException(result);
    if (!ok) ReportException("LoadScript");
    JS_FreeValue(m_ctx, result);
    return ok;
}

void ScriptEngine::RegisterJSFrameCallback(JSValue fn)
{
    // Called from JS code running on the load thread — no extra lock needed
    // because we're already inside the m_jsMutex via LoadScript.
    m_frameCallbackRefs.push_back(fn);
}

void ScriptEngine::RegisterJSBreakpointCallback(uint32_t address, JSValue fn)
{
    if (m_bpCallbackRefs.empty()) ++s_breakpointEngines;
    m_bpCallbackRefs[address].push_back(fn);
}

void ScriptEngine::RegisterJSInputCallback(JSValue fn)
{
    m_inputCallbackRefs.push_back(fn);
}

bool ScriptEngine::FireInputCallback(const std::string& text)
{
    // A limited wait: the script can be about to block in emu.input() on
    // another thread, which only this (UI) thread can answer.
    JsLock lock(*this, std::chrono::milliseconds(250));
    if (!lock) return false;
    // Checked under the lock: Shutdown can run on another thread.
    if (!m_ctx || m_stopRequested || m_inputCallbackRefs.empty()) return true;
    JS_UpdateStackTop(m_rt);

    JSValue arg = JS_NewStringLen(m_ctx, text.c_str(), text.size());
    for (JSValue fn : m_inputCallbackRefs) {
        JSValue ret = JS_Call(m_ctx, fn, JS_UNDEFINED, 1, &arg);
        if (JS_IsException(ret)) ReportException("on_input");
        JS_FreeValue(m_ctx, ret);
        if (m_stopRequested) break;
    }
    JS_FreeValue(m_ctx, arg);
    return true;
}

int ScriptEngine::InterruptHandler(JSRuntime*, void* opaque)
{
    // QuickJS polls this every few thousand operations while JS runs.
    ScriptEngine* engine = static_cast<ScriptEngine*>(opaque);
    if (engine->m_stopRequested)
        return 1;
    if (!engine->m_callbackDeadlineSet ||
        std::chrono::steady_clock::now() < engine->m_callbackDeadline)
        return 0;
    engine->m_callbackTimedOut = true;
    return 1; // throws an uncatchable "interrupted" error in the script
}

// Needs m_jsMutex.
bool ScriptEngine::CallWithTimeLimit(JSValue fn, int argc, JSValue* argv, const char* name)
{
    m_callbackTimedOut = false;
    m_callbackDeadline = std::chrono::steady_clock::now() + kCallbackTimeLimit;
    m_callbackDeadlineSet = true;
    JSValue ret = JS_Call(m_ctx, fn, JS_UNDEFINED, argc, argv);
    m_callbackDeadlineSet = false;

    if (m_callbackTimedOut) {
        JS_FreeValue(m_ctx, JS_GetException(m_ctx));
        JS_FreeValue(m_ctx, ret);
        m_emuCallbacksDisabled = true;
        EmitOutput(std::string("[stopped] ") + name + " ran longer than " +
                   std::to_string(kCallbackTimeLimit.count()) +
                   " ms; its on_frame and breakpoint callbacks are off until you stop and load the script again");
        return false;
    }

    if (JS_IsException(ret)) ReportException(name);
    JS_FreeValue(m_ctx, ret);
    return true;
}

bool ScriptEngine::PromptBlocksNetplay() const
{
    return m_prompting && CoreIsSynchronizedNetplayActive();
}

void ScriptEngine::FireFrameCallbacks()
{
    if (m_emuCallbacksDisabled || PromptBlocksNetplay()) return;

    JsLock lock(*this);
    // Checked under the lock: Shutdown can run on another thread.
    if (!m_ctx || m_stopRequested || m_frameCallbackRefs.empty()) return;
    // Re-anchor stack limit to the calling (emulation) thread's stack.
    JS_UpdateStackTop(m_rt);

    for (JSValue fn : m_frameCallbackRefs) {
        if (!CallWithTimeLimit(fn, 0, nullptr, "on_frame") || m_stopRequested) break;
    }
}

void ScriptEngine::FireBreakpointCallback(uint32_t pc)
{
    if (m_emuCallbacksDisabled || PromptBlocksNetplay()) return;

    JsLock lock(*this);
    // Checked under the lock: Shutdown can run on another thread.
    if (!m_ctx || m_stopRequested) return;
    auto it = m_bpCallbackRefs.find(pc);
    if (it == m_bpCallbackRefs.end()) return;
    JS_UpdateStackTop(m_rt);

    JSValue pcVal = JS_NewUint32(m_ctx, pc);
    for (JSValue fn : it->second) {
        if (!CallWithTimeLimit(fn, 1, &pcVal, "on_breakpoint") || m_stopRequested) break;
    }
    JS_FreeValue(m_ctx, pcVal);
}

void ScriptEngine::Shutdown()
{
    m_running = false;
    m_stopRequested = true;
    FreeRuntimeIfStopped();
}

void ScriptEngine::FreeRuntimeIfStopped()
{
    // The holder of the lock does this again when it releases it.
    if (!m_stopRequested || m_jsOwner == std::this_thread::get_id() || !m_jsMutex.try_lock())
        return;
    FreeRuntime();
    m_jsMutex.unlock();
}

void ScriptEngine::FreeRuntime()
{
    if (!m_ctx) return;
    FreeCallbackRefs();
    JS_FreeContext(m_ctx); m_ctx = nullptr;
    js_std_free_handlers(m_rt);
    JS_FreeRuntime(m_rt);  m_rt  = nullptr;
}

void ScriptEngine::SetOutputCallback(ScriptOutputCallbackFunc cb)
{
    std::lock_guard<std::mutex> lock(m_outputMutex);
    m_outputCallback = std::move(cb);
}

void ScriptEngine::SetInputPromptCallback(ScriptInputPromptCallbackFunc cb)
{
    std::lock_guard<std::mutex> lock(m_inputPromptMutex);
    m_inputPromptCallback = std::move(cb);
}

std::string ScriptEngine::DoInputPrompt(const std::string& message)
{
    if (m_stopRequested) return kScriptInputCancelled;
    ScriptInputPromptCallbackFunc cb;
    { std::lock_guard<std::mutex> lock(m_inputPromptMutex); cb = m_inputPromptCallback; }
    // Set before looking at netplay again: a match that starts in between is
    // either seen here, or sees the prompt and doesn't wait for this script.
    m_prompting = true;
    if (CoreIsSynchronizedNetplayActive()) {
        m_prompting = false;
        return kScriptInputCancelled;
    }
    std::string result = cb ? cb(message) : "";
    m_prompting = false;
    // stopped while it waited: an answer that still arrives must not resume it
    return m_stopRequested ? std::string(kScriptInputCancelled) : result;
}

void ScriptEngine::EmitOutput(const std::string& line)
{
    ScriptOutputCallbackFunc cb;
    { std::lock_guard<std::mutex> lock(m_outputMutex); cb = m_outputCallback; }
    if (cb) cb(line);
    else    std::cerr << line << '\n';
}

bool ScriptEngine::ReportException(const std::string& ctx_name)
{
    JSValue exc = JS_GetException(m_ctx);
    if (m_stopRequested) { // the interruption that stopping it caused
        JS_FreeValue(m_ctx, exc);
        return false;
    }

    // Convert to string — use JS_TAG checks to avoid triggering more JS calls
    // while exception handling might itself be in a bad state.
    JSValue msg = JS_ToString(m_ctx, exc);
    if (!JS_IsException(msg)) {
        const char* str = JS_ToCString(m_ctx, msg);
        if (str) { EmitOutput(std::string("[error] ") + str); JS_FreeCString(m_ctx, str); }
        JS_FreeValue(m_ctx, msg);
    } else {
        JS_FreeValue(m_ctx, JS_GetException(m_ctx)); // clear secondary exception
        EmitOutput("[error] (unknown exception in " + ctx_name + ")");
    }

    // Stack trace
    JSValue stack = JS_GetPropertyStr(m_ctx, exc, "stack");
    if (!JS_IsException(stack) && !JS_IsUndefined(stack)) {
        const char* st = JS_ToCString(m_ctx, stack);
        if (st && st[0] != '\0') { EmitOutput(st); }
        JS_FreeCString(m_ctx, st);
    }
    JS_FreeValue(m_ctx, stack);
    JS_FreeValue(m_ctx, exc);
    return false;
}

void ScriptEngine::FreeCallbackRefs()
{
    for (JSValue v : m_frameCallbackRefs) JS_FreeValue(m_ctx, v);
    m_frameCallbackRefs.clear();
    for (auto& [addr, refs] : m_bpCallbackRefs)
        for (JSValue v : refs) JS_FreeValue(m_ctx, v);
    if (!m_bpCallbackRefs.empty()) --s_breakpointEngines;
    m_bpCallbackRefs.clear();
    for (JSValue v : m_inputCallbackRefs) JS_FreeValue(m_ctx, v);
    m_inputCallbackRefs.clear();
}
