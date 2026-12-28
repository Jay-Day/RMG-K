/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 *  Copyright (C) 2020-2025 Rosalie Wanders <rosalie@mailbox.org>
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License version 3.
 *  You should have received a copy of the GNU General Public License
 *  along with this program. If not, see <https://www.gnu.org/licenses/>.
 */
#ifndef RMGK_SCRIPT_ENGINE_HPP
#define RMGK_SCRIPT_ENGINE_HPP

#include <quickjs.h>

#include <atomic>
#include <chrono>
#include <string>
#include <functional>
#include <vector>
#include <mutex>
#include <thread>
#include <unordered_map>

using ScriptOutputCallbackFunc  = std::function<void(const std::string&)>;
using ScriptInputPromptCallbackFunc = std::function<std::string(const std::string&)>;

// Retrieve the ScriptEngine* stored in a JSContext's opaque slot.
class ScriptEngine;
ScriptEngine* GetEngineFromContext(JSContext* ctx);

class ScriptEngine {
public:
    ScriptEngine();
    ~ScriptEngine();

    // Whether any engine has a breakpoint hook registered.
    static bool AnyBreakpoints() { return s_breakpointEngines > 0; }

    bool Initialize();
    bool LoadScript(const std::string& filepath);

    // Called directly from the emulation thread — executes callbacks synchronously.
    void FireFrameCallbacks();
    void FireBreakpointCallback(uint32_t pc);

    // Called from the UI thread when the user submits text input. Returns false
    // when the script is busy and the text wasn't delivered.
    bool FireInputCallback(const std::string& text);

    bool IsRunning() const { return m_running; }
    bool HasCallbacks() const {
        return !m_frameCallbackRefs.empty() ||
               !m_bpCallbackRefs.empty()   ||
               !m_inputCallbackRefs.empty();
    }
    // Stops the script. Never blocks: while its JavaScript is running (also
    // further up this thread's stack, in a nested event loop) the runtime is
    // freed once that returns, and meanwhile the script is interrupted and
    // emu.input() throws.
    void Shutdown();

    void SetOutputCallback(ScriptOutputCallbackFunc callback);
    void EmitOutput(const std::string& line);

    void SetInputPromptCallback(ScriptInputPromptCallbackFunc callback);
    std::string DoInputPrompt(const std::string& message);

    // Called from JS C-function glue during script load (same thread as JS_Eval).
    void RegisterJSFrameCallback(JSValue fn);
    void RegisterJSBreakpointCallback(uint32_t address, JSValue fn);
    void RegisterJSInputCallback(JSValue fn);

    JSContext* GetContext() { return m_ctx; }

    ScriptOutputCallbackFunc CopyOutputCallback() {
        std::lock_guard<std::mutex> lock(m_outputMutex);
        return m_outputCallback;
    }

private:
    static inline std::atomic<int> s_breakpointEngines{0};

    JSRuntime* m_rt  = nullptr;
    JSContext* m_ctx = nullptr;
    std::atomic<bool> m_running{false};

    std::vector<JSValue>                               m_frameCallbackRefs;
    std::unordered_map<uint32_t, std::vector<JSValue>> m_bpCallbackRefs;
    std::vector<JSValue>                               m_inputCallbackRefs;

    // Serializes all JS context access (load vs. fire can come from different threads).
    std::timed_mutex m_jsMutex;
    std::atomic<std::thread::id> m_jsOwner{};
    std::atomic<bool> m_stopRequested{false};
    // Set while the script waits in emu.input(), holding m_jsMutex.
    std::atomic<bool> m_prompting{false};

    // Holds m_jsMutex; releasing it frees a runtime that was stopped meanwhile.
    class JsLock {
    public:
        explicit JsLock(ScriptEngine& engine) : m_engine(engine), m_owns(true) {
            m_engine.m_jsMutex.lock();
            m_engine.m_jsOwner = std::this_thread::get_id();
        }
        JsLock(ScriptEngine& engine, std::chrono::milliseconds timeout) : m_engine(engine) {
            // locking it twice on one thread is undefined, so that fails too
            m_owns = m_engine.m_jsOwner != std::this_thread::get_id() &&
                     m_engine.m_jsMutex.try_lock_for(timeout);
            if (m_owns) m_engine.m_jsOwner = std::this_thread::get_id();
        }
        ~JsLock() {
            if (!m_owns) return;
            m_engine.m_jsOwner = std::thread::id();
            m_engine.m_jsMutex.unlock();
            m_engine.FreeRuntimeIfStopped();
        }
        explicit operator bool() const { return m_owns; }

    private:
        ScriptEngine& m_engine;
        bool m_owns;
    };

    void FreeRuntimeIfStopped();
    void FreeRuntime(); // needs m_jsMutex

    // Whether the emulation thread must skip this script's callbacks: waiting
    // for a prompt to be answered would stall every player of a match.
    bool PromptBlocksNetplay() const;

    ScriptOutputCallbackFunc        m_outputCallback;
    std::mutex                      m_outputMutex;

    ScriptInputPromptCallbackFunc   m_inputPromptCallback;
    std::mutex                      m_inputPromptMutex;

    // Time limit for one emulation-thread callback. A callback still running
    // at the deadline is interrupted and the script's on_frame/breakpoint
    // callbacks are turned off, so a slow or looping script can't stall
    // emulation (or, in netplay, every player).
    static constexpr std::chrono::milliseconds kCallbackTimeLimit{10};
    std::chrono::steady_clock::time_point m_callbackDeadline{};
    bool m_callbackDeadlineSet = false;
    bool m_callbackTimedOut = false;
    std::atomic<bool> m_emuCallbacksDisabled{false};
    static int InterruptHandler(JSRuntime* rt, void* opaque);
    // Runs fn under the time limit. Returns false when it timed out.
    bool CallWithTimeLimit(JSValue fn, int argc, JSValue* argv, const char* name);

    void FreeCallbackRefs();
    bool ReportException(const std::string& context);
};

#endif // RMGK_SCRIPT_ENGINE_HPP
