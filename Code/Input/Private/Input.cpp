module;

#include "ImguiGmf.h"

module Input;

import Core;
import Core.SDL;
import Core.Window;
import Core.imgui;

import UI;

import :Input;

OC_FWD_ATTACH_BEGIN

bool Input::initialize()
{
    m_pKeyStates = SDL_GetKeyboardState(nullptr);
    return true;
}

bool Input::isKeyDownByName(const char* keyName) const
{
    return m_pKeyStates != nullptr && m_pKeyStates[scancodeFromName(keyName)];
}

void Input::update(double deltaSec)
{
    ProfileScope profileScope("Input", EProfileCategory::Input);
    ImGuiIO& imguiIO = ImGui::GetIO();

    // Waits out the rare case where the window thread is still mid-pump. Everything below runs on main.
    {
        ProfileScope waitScope("Input wait pump", EProfileCategory::Wait);
        m_window->waitPumpDone();
    }
    oc::vector<SDL_Event>& events = m_window->lockEvents();
    for (SDL_Event& evt : events)
    {
        ImGui_ImplSDL3_ProcessEvent(&evt);
        if (evt.type == SDL_EVENT_KEY_DOWN)
            Globals::ui.handleKeyEvent(evt);

        // Capture gate, Script Editor and Esc rules: see CONTEXT.md, The ImGui capture gate.
        const bool escapeDown = evt.type == SDL_EVENT_KEY_DOWN && evt.key.scancode == SDL_SCANCODE_ESCAPE
            && !imguiIO.WantTextInput && !Globals::ui.isScriptEditorFocused();
        if (evt.type >= SDL_EVENT_KEY_DOWN && evt.type <= SDL_EVENT_TEXT_INPUT
            && (imguiIO.WantCaptureKeyboard || imguiIO.WantTextInput || Globals::ui.isScriptEditorFocused())
            && !Globals::ui.isViewportFocused() && !escapeDown)
            continue;
        if (!(evt.type == SDL_EVENT_MOUSE_BUTTON_UP && evt.button.button == 1 && Globals::ui.isViewportGrabbed()))
            if (evt.type >= SDL_EVENT_MOUSE_MOTION && evt.type <= SDL_EVENT_MOUSE_WHEEL && (imguiIO.WantCaptureMouse && (!Globals::ui.isViewportFocused() || Globals::ui.isViewportGrabbed())))
                continue;

        if (evt.type >= SDL_EVENT_WINDOW_FIRST && evt.type <= SDL_EVENT_WINDOW_LAST)
        {
            for (auto& listener : m_systemEventListeners)
                if (listener->onWindowEvent) listener->onWindowEvent(evt.window);
        }

        switch (evt.type)
        {
        case SDL_EVENT_WINDOW_FOCUS_GAINED:
            m_windowHasFocus = true;
            break;
        case SDL_EVENT_WINDOW_FOCUS_LOST:
            m_windowHasFocus = false;
            break;
        case SDL_EVENT_QUIT:
            for (auto& listener : m_systemEventListeners)
                if (listener->onQuit) listener->onQuit();
            break;
        case SDL_EVENT_MOUSE_MOTION:
            for (auto& listener : m_mouseListeners)
                if (listener->onMouseMoved) listener->onMouseMoved(evt.motion);
            break;
        case SDL_EVENT_MOUSE_WHEEL:
            for (auto& listener : m_mouseListeners)
                if (listener->onMouseWheelMoved) listener->onMouseWheelMoved(evt.wheel);
            break;
        case SDL_EVENT_MOUSE_BUTTON_DOWN:
        {
            ProfileScope scope("Mouse button dispatch", EProfileCategory::Input);
            for (auto& listener : m_mouseListeners)
                if (listener->onMousePressed) listener->onMousePressed(evt.button);
            break;
        }
        case SDL_EVENT_MOUSE_BUTTON_UP:
        {
            ProfileScope scope("Mouse button dispatch", EProfileCategory::Input);
            for (auto& listener : m_mouseListeners)
                if (listener->onMouseReleased) listener->onMouseReleased(evt.button);
            break;
        }
        case SDL_EVENT_KEY_DOWN:
            if (evt.key.repeat == 0)
            {
                ProfileScope scope("Key dispatch", EProfileCategory::Input);
                for (auto& listener : m_keyboardListeners)
                    if (listener->onKeyPressed) listener->onKeyPressed(evt.key);
            }
            break;
        case SDL_EVENT_KEY_UP:
            if (evt.key.repeat == 0)
            {
                ProfileScope scope("Key dispatch", EProfileCategory::Input);
                for (auto& listener : m_keyboardListeners)
                    if (listener->onKeyReleased) listener->onKeyReleased(evt.key);
            }
            break;
        default:
            break;
        }
    }
    events.clear();
    m_window->unlockEvents();
}

OC_FWD_ATTACH_END