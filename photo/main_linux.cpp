// The window on Linux. Lightroom and Capture One do not exist there: this one is for tests.
#include <cstdlib>
#include <GLFW/glfw3.h>

#include "app.h"
#include "imgui.h"
#include "imgui_impl_glfw.h"
#include "imgui_impl_opengl3.h"

namespace fs = std::filesystem;

int main(int argc, char** argv) {
    if (!glfwInit()) return 1;
    glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 3);
    glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 3);
    glfwWindowHint(GLFW_OPENGL_PROFILE, GLFW_OPENGL_CORE_PROFILE);
    const char* size = std::getenv("THORIUM_SCALE");
    const float scale = size ? float(std::atof(size)) : 1;
    GLFWwindow* w = glfwCreateWindow(int(1440 * scale), int(900 * scale), "Thorium", nullptr, nullptr);
    if (!w) return 1;
    glfwMakeContextCurrent(w);
    ImGui::CreateContext();
    photo::App::style(scale);
    ImGui_ImplGlfw_InitForOpenGL(w, true);
    ImGui_ImplOpenGL3_Init();
    {
        photo::System s;
        const char* memory = std::getenv("THORIUM_MEMORY");
        s.memory = memory ? fs::path(memory) : fs::path(std::getenv("HOME")) / ".local/share/Thorium";
        s.resources = fs::canonical("/proc/self/exe").parent_path() / "Resources";
        s.wake = [] { glfwPostEmptyEvent(); };
        s.saveAs = [](const fs::path& p) { return p; };
        photo::App app(s);
        std::vector<fs::path> files(argv + 1, argv + argc);
        app.open(files);
        while (!app.done()) {
            if (app.moving()) glfwWaitEventsTimeout(1 / 60.0); else glfwWaitEventsTimeout(0.5);
            if (glfwWindowShouldClose(w)) { glfwSetWindowShouldClose(w, 0); app.askToClose(); }
            ImGui_ImplOpenGL3_NewFrame();
            ImGui_ImplGlfw_NewFrame();
            ImGui::NewFrame();
            app.frame();
            ImGui::Render();
            int pw, ph;
            glfwGetFramebufferSize(w, &pw, &ph);
            glViewport(0, 0, pw, ph);
            glClear(GL_COLOR_BUFFER_BIT);
            ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
            glfwSwapBuffers(w);
            glfwSetWindowTitle(w, app.title().c_str());
        }
        glfwHideWindow(w);
    }
    ImGui_ImplOpenGL3_Shutdown();
    ImGui_ImplGlfw_Shutdown();
    ImGui::DestroyContext();
    glfwTerminate();
}
