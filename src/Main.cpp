#include "CrossWindow/CrossWindow.h"
#include "Renderer.h"
#include "ModelLoader.h"

void xmain(int argc, const char** argv)
{
    // 🖼️ Create a window
    xwin::EventQueue eventQueue;
    xwin::Window window;

    xwin::WindowDesc windowDesc;
    windowDesc.name = "MainWindow";
    windowDesc.title = "Hello Triangle";
    windowDesc.visible = true;
    windowDesc.width = 1280;
    windowDesc.height = 720;
    //windowDesc.fullscreen = true;
    window.create(windowDesc, eventQueue);

    // 📸 Create a renderer
    Renderer renderer(window);

    // 🏁 Engine loop
    bool isRunning = true;
    while (isRunning)
    {
        bool shouldRender = true;

        // ♻️ Update the event queue
        eventQueue.update();

        // 🎈 Iterate through that queue:
        while (!eventQueue.empty())
        {
            //Update Events
            const xwin::Event& event = eventQueue.front();

            if (event.type == xwin::EventType::Resize)
            {
                const xwin::ResizeData data = event.data.resize;
                renderer.resize(data.width, data.height);
                shouldRender = false;
            }

            if (event.type == xwin::EventType::MouseInput)
            {
                const xwin::MouseInputData data = event.data.mouseInput;
                const bool pressed = data.state == xwin::ButtonState::Pressed;
                if (data.button == xwin::MouseInput::Left)
                {
                    renderer.onMouseButton(true, pressed, false);
                }
                else if (data.button == xwin::MouseInput::Right)
                {
                    renderer.onMouseButton(false, pressed, true);
                }
            }

            if (event.type == xwin::EventType::MouseMove)
            {
                const xwin::MouseMoveData data = event.data.mouseMove;
                renderer.onMouseMove(static_cast<int>(data.x),
                                     static_cast<int>(data.y),
                                     data.deltax, data.deltay);
            }

            if (event.type == xwin::EventType::MouseWheel)
            {
                renderer.onMouseWheel(static_cast<float>(event.data.mouseWheel.delta));
            }

            if (event.type == xwin::EventType::Keyboard)
            {
                const xwin::KeyboardData data = event.data.keyboard;
                renderer.onKey(data.key, data.state == xwin::ButtonState::Pressed,
                               data.modifiers.shift);
            }

            if (event.type == xwin::EventType::Close)
            {
                window.close();
                shouldRender = false;
                isRunning = false;
            }

            eventQueue.pop();
        }

        // ✨ Update Visuals
        if (shouldRender)
        {
            renderer.render();
        }
    }

}
