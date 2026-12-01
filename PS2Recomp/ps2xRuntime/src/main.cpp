#include "ps2_runtime.h"
#include "games_database.h"
#if defined(PS2X_ENABLE_DEBUG_UI) && !defined(PLATFORM_VITA)
#include "ps2_debug_panel.h"
#endif

#ifdef _DEBUG
#include "ps2_log.h"
#endif

#include <iostream>
#include <fstream>
#include <string>
#include <filesystem>
#include <exception>
#include <algorithm>
#include <cstdlib>
#include <memory>
#include <cstdio>
#include <ctime>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

#if defined(__ANDROID__)
#include <android/log.h>
#include <unistd.h>
#include <thread>
#include <cstdio>
#include <cstring>
#endif

namespace
{
#if defined(__ANDROID__)
    int g_logcatPipeFds[2]{-1, -1};
    std::thread g_logcatThread;

    void stopLogcatRedirect()
    {
        std::fflush(stdout);
        std::fflush(stderr);
        close(STDOUT_FILENO);
        close(STDERR_FILENO);
        if (g_logcatPipeFds[1] >= 0)
        {
            close(g_logcatPipeFds[1]);
            g_logcatPipeFds[1] = -1;
        }
        if (g_logcatThread.joinable())
        {
            g_logcatThread.join();
        }
    }

    void redirectStdioToLogcat()
    {
        if (pipe(g_logcatPipeFds) != 0)
        {
            return;
        }

        setvbuf(stdout, nullptr, _IOLBF, 0);
        setvbuf(stderr, nullptr, _IONBF, 0);
        dup2(g_logcatPipeFds[1], STDOUT_FILENO);
        dup2(g_logcatPipeFds[1], STDERR_FILENO);

        g_logcatThread = std::thread([]()
                                     {
                                         FILE *reader = fdopen(g_logcatPipeFds[0], "r");
                                         if (!reader)
                                         {
                                             return;
                                         }
                                         char line[1024];
                                         while (fgets(line, sizeof(line), reader))
                                         {
                                             size_t len = std::strlen(line);
                                             if (len > 0 && line[len - 1] == '\n')
                                             {
                                                 line[len - 1] = '\0';
                                             }
                                             __android_log_write(ANDROID_LOG_INFO, "ps2x", line);
                                         }
                                         fclose(reader);
                                         g_logcatPipeFds[0] = -1;
                                     });
        if (std::atexit(stopLogcatRedirect) != 0)
        {
            close(STDOUT_FILENO);
            close(STDERR_FILENO);
            close(g_logcatPipeFds[1]);
            g_logcatPipeFds[1] = -1;
            if (g_logcatThread.joinable())
            {
                g_logcatThread.join();
            }
        }
    }
#endif

    void appendCrashLog(const std::string &msg)
    {
        std::cerr << msg << std::endl;
        std::cerr.flush();
        const char *envPath = std::getenv("GT3_CRASH_LOG");
        const std::filesystem::path logPath =
            (envPath && envPath[0] != '\0')
                ? std::filesystem::path(envPath)
                : (std::filesystem::current_path() / "ultimo_crash.log");
        try
        {
            if (logPath.has_parent_path())
                std::filesystem::create_directories(logPath.parent_path());
            std::ofstream ofs(logPath, std::ios::app);
            if (ofs)
            {
                std::time_t now = std::time(nullptr);
                char ts[32] = {};
                if (std::tm *lt = std::localtime(&now))
                    std::strftime(ts, sizeof(ts), "%Y-%m-%d %H:%M:%S", lt);
                ofs << "[" << ts << "] " << msg << "\n";
                ofs.flush();
            }
        }
        catch (...)
        {
        }
    }

#if defined(_WIN32)
    LONG WINAPI gt3UnhandledExceptionFilter(EXCEPTION_POINTERS *ep)
    {
        char buf[512] = {};
        const DWORD code = (ep && ep->ExceptionRecord) ? ep->ExceptionRecord->ExceptionCode : 0u;
        const void *addr = (ep && ep->ExceptionRecord) ? ep->ExceptionRecord->ExceptionAddress : nullptr;
        HMODULE mod = nullptr;
        char modName[260] = "<unknown>";
        uintptr_t modOff = 0u;
        if (addr && GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                       reinterpret_cast<LPCSTR>(addr), &mod) && mod)
        {
            GetModuleFileNameA(mod, modName, sizeof(modName));
            modOff = reinterpret_cast<uintptr_t>(addr) - reinterpret_cast<uintptr_t>(mod);
        }
        std::snprintf(buf, sizeof(buf),
                      "[SEH-CRASH] code=0x%08lX addr=%p module=%s+0x%llX tid=%lu",
                      static_cast<unsigned long>(code), addr, modName,
                      static_cast<unsigned long long>(modOff),
                      static_cast<unsigned long>(GetCurrentThreadId()));
        appendCrashLog(buf);
        return EXCEPTION_EXECUTE_HANDLER;
    }
#endif

    void setupTerminateLogger() // to help on release build crashs
    {
#if defined(_WIN32)
        SetUnhandledExceptionFilter(gt3UnhandledExceptionFilter);
#endif
        std::set_terminate([]()
                           {
                               std::string msg = "[terminate] unhandled exception";
                               const std::exception_ptr ep = std::current_exception();
                               if (ep)
                               {
                                   try
                                   {
                                       std::rethrow_exception(ep);
                                   }
                                   catch (const std::system_error &e)
                                   {
                                       msg = std::string("[terminate] std::system_error code=") +
                                             std::to_string(e.code().value()) +
                                             " category=" + e.code().category().name() +
                                             " message=" + e.what();
                                   }
                                   catch (const std::exception &e)
                                   {
                                       msg = std::string("[terminate] std::exception: ") + e.what();
                                   }
                                   catch (...)
                                   {
                                       msg = "[terminate] non-std exception";
                                   }
                               }
                               appendCrashLog(msg);
                               std::abort(); });
    }

    std::string normalizeGameId(const std::string &folderName)
    {
        std::string result = folderName;

        size_t underscore = result.find('_');
        if (underscore != std::string::npos)
            result[underscore] = '-';

        size_t dot = result.find('.');
        if (dot != std::string::npos)
            result.erase(dot, 1);

        std::ranges::transform(result, result.begin(), [](unsigned char character)
                               { return static_cast<char>(std::toupper(character)); });

        return result;
    }

    std::filesystem::path getExecutablePath(int argc, char *argv[])
    {
        if (argc >= 2 && argv[1] && argv[1][0] != '\0')
        {
            std::cout << "Using argv boot path" << std::endl;
            return std::filesystem::path(argv[1]);
        }
#if defined(PS2X_DEFAULT_BOOT_ELF)
        std::cout << "Using default boot file" << std::endl;
        const std::filesystem::path configuredPath = std::filesystem::path(PS2X_DEFAULT_BOOT_ELF);
#if defined(PLATFORM_VITA)
        return configuredPath;
#endif
        if (configuredPath.is_absolute())
        {
            return configuredPath;
        }
        return (std::filesystem::current_path() / configuredPath).lexically_normal();
#else
        throw std::runtime_error("Unable to determine executable path. Pass the guest ELF as argv[1] or define PS2X_DEFAULT_BOOT_ELF.");
#endif
    }
}

int main(int argc, char *argv[])
{
#if defined(__ANDROID__)
    redirectStdioToLogcat();
#endif
    setupTerminateLogger();

    try
    {
        std::filesystem::path pathObj = getExecutablePath(argc, argv);

        std::string filePathStr = pathObj.string();
        std::string elfName = pathObj.filename().string();
        std::string normalizedId = normalizeGameId(elfName);

        std::string windowTitle = "PS2-Recomp | ";
        const char *gameName = getGameName(normalizedId);

#if !defined(PLATFORM_VITA)
        if (gameName)
        {
            windowTitle += std::string(gameName) + " | " + elfName;
        }
        else
#endif
        {
            windowTitle += elfName;
        }

        auto runtime = std::make_unique<PS2Runtime>();
#if defined(PS2X_ENABLE_DEBUG_UI) && !defined(PLATFORM_VITA)
        // This hook is to prevent leak rlimgui deps to recompiler etc
        PS2DebugPanel debugPanel;
        runtime->setDebugUiCallbacks(
            [](PS2Runtime &rt, void *userData)
            {
                (void)rt;
                static_cast<PS2DebugPanel *>(userData)->initialize();
            },
            [](PS2Runtime &rt, void *userData)
            {
                static_cast<PS2DebugPanel *>(userData)->draw(rt);
            },
            [](PS2Runtime &rt, void *userData)
            {
                (void)rt;
                static_cast<PS2DebugPanel *>(userData)->shutdown();
            },
            &debugPanel);
#endif
        if (!runtime->initialize(windowTitle.c_str()))
        {
            std::cerr << "Failed to initialize PS2 runtime" << std::endl;
            return 1;
        }

        if (!runtime->loadELF(filePathStr))
        {
            std::cerr << "Failed to load ELF file: " << filePathStr << std::endl;
            return 1;
        }

        // Local GT3 experiment: use the user's disc image for CD/IOP reads.
        // The ELF remains argv[1]; no disc contents are bundled in the runner.
        if (argc >= 3)
        {
            auto ioPaths = PS2Runtime::getIoPaths();
            ioPaths.cdImage = std::filesystem::path(argv[2]);
            PS2Runtime::setIoPaths(ioPaths);
        }

        runtime->run();

#ifdef _DEBUG
        ps2_log::print_saved_location();
#endif
        std::cout.flush();
        std::cerr.flush();
        std::_Exit(0);
    }
    catch (const std::exception &e)
    {
        appendCrashLog(std::string("[main] fatal exception: ") + e.what());
    }
    catch (...)
    {
        appendCrashLog("[main] fatal exception: unknown");
    }

    std::cout.flush();
    std::cerr.flush();
    std::_Exit(1);
}
