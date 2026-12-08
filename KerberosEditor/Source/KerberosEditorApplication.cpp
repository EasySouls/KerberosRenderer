#include <KerberosEngine.hpp>
#include <EntryPoint.hpp>

#include "EditorLayer.hpp"

#include <stdexcept>
#include <string>
#include <string_view>

namespace Kerberos {

namespace {

std::filesystem::path GetExecutablePath(const ApplicationCommandLineArgs& args)
{
#ifdef KBR_PLATFORM_WINDOWS
    std::wstring buffer(MAX_PATH, L'\0');
    for (;;)
    {
        const DWORD length = GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
        if (length == 0)
            break;

        if (length < buffer.size())
        {
            buffer.resize(length);
            return std::filesystem::path(buffer);
        }
        buffer.resize(buffer.size() * 2);
    }
#endif

    if (args.Count > 0 && args.Args[0] != nullptr)
    {
        return std::filesystem::absolute(args.Args[0]);
    }
    return std::filesystem::current_path();
}

bool IsEngineRoot(const std::filesystem::path& dir)
{
    std::error_code ec;
    // KerberosEditor/Assets/Shaders is guaranteed to exist
    return std::filesystem::is_directory(dir / "Assets" / "Shaders", ec);
}

std::filesystem::path FindEngineRoot(const std::filesystem::path& start)
{
    for (auto dir = start; !dir.empty(); dir = dir.parent_path())
    {
        // Packaged layout: the executable directory (or an ancestor) is the
        // engine content root itself.
        if (IsEngineRoot(dir))
            return dir;

        // Source-tree layout: <repo>/KerberosEditor/Assets/Shaders.
        if (IsEngineRoot(dir / "KerberosEditor"))
            return dir / "KerberosEditor";

        if (dir == dir.root_path())
            break;
    }

    return {};
}

void ParseAutomationPort(const std::string_view value, ApplicationSpecification& specification)
{
    try
    {
        const int port = std::stoi(std::string(value));
        if (port < 1 || port > 65535)
            throw std::out_of_range("port");
        specification.AutomationPort = static_cast<std::uint16_t>(port);
    }
    catch (const std::exception&)
    {
        throw std::runtime_error("Invalid --automation-port value: " + std::string(value));
    }
}

vk::PresentModeKHR ParsePresentMode(const std::string_view value)
{
    if (value == "immediate")
        return vk::PresentModeKHR::eImmediate;
    if (value == "mailbox")
        return vk::PresentModeKHR::eMailbox;
    if (value == "fifo")
        return vk::PresentModeKHR::eFifo;
    throw std::runtime_error("Invalid --present-mode value: " + std::string(value));
}

void ParseCommandLine(const ApplicationCommandLineArgs args, ApplicationSpecification& specification)
{
    for (int index = 1; index < args.Count; ++index)
    {
        const std::string_view argument(args.Args[index] != nullptr ? args.Args[index] : "");

        if (argument == "--project" && index + 1 < args.Count)
        {
            specification.StartupProjectPath = args.Args[++index];
        }
        else if (argument.starts_with("--project="))
        {
            specification.StartupProjectPath = argument.substr(std::string_view("--project=").size());
        }
        else if (argument == "--automation")
        {
            specification.AutomationPort = 45454;
        }
        else if (argument == "--automation-port" && index + 1 < args.Count)
        {
            ParseAutomationPort(args.Args[++index], specification);
        }
        else if (argument.starts_with("--automation-port="))
        {
            ParseAutomationPort(argument.substr(std::string_view("--automation-port=").size()), specification);
        }
        else if (argument == "--automation-port-file" && index + 1 < args.Count)
        {
            specification.AutomationPortFile = args.Args[++index];
        }
        else if (argument.starts_with("--automation-port-file="))
        {
            specification.AutomationPortFile = argument.substr(std::string_view("--automation-port-file=").size());
        }
        else if (argument == "--present-mode" && index + 1 < args.Count)
        {
            specification.PresentModeOverride = ParsePresentMode(args.Args[++index]);
        }
        else if (argument.starts_with("--present-mode="))
        {
            specification.PresentModeOverride =
                ParsePresentMode(argument.substr(std::string_view("--present-mode=").size()));
        }
        else if (argument == "--headless")
        {
            specification.Headless = true;
        }
        else if (argument == "--engine-root" && index + 1 < args.Count)
        {
            specification.EngineRoot = args.Args[++index];
        }
        else if (argument.starts_with("--engine-root="))
        {
            specification.EngineRoot = argument.substr(std::string_view("--engine-root=").size());
        }
        else if (argument == "--working-directory" && index + 1 < args.Count)
        {
            specification.WorkingDirectory = args.Args[++index];
        }
        else if (argument.starts_with("--working-directory="))
        {
            specification.WorkingDirectory = argument.substr(std::string_view("--working-directory=").size());
        }
        else if (!argument.starts_with("--") && specification.StartupProjectPath.empty())
        {
            specification.StartupProjectPath = argument;
        }
    }
}

class KerberosEditorApp : public Application
{
public:
    explicit KerberosEditorApp(const ApplicationSpecification& spec)
        : Application(spec)
    {
        PushLayer<EditorLayer>();
    }

    ~KerberosEditorApp() override = default;
	
    KerberosEditorApp(const KerberosEditorApp& other) = delete;
    KerberosEditorApp(KerberosEditorApp&& other) noexcept = delete;
    KerberosEditorApp& operator=(const KerberosEditorApp& other) = delete;
    KerberosEditorApp& operator=(KerberosEditorApp&& other) noexcept = delete;
};

}

Application* CreateApplication(const ApplicationCommandLineArgs args)
{
    ApplicationSpecification spec;
    spec.Name = "Kerberos Editor";
    spec.CommandLineArgs = args;
    ParseCommandLine(args, spec);

    if (spec.EngineRoot.empty())
    {
        const std::filesystem::path exeDir = GetExecutablePath(args).parent_path();

        std::filesystem::path engineRoot = FindEngineRoot(exeDir);

        // Also try the directory the user launched from.
        if (engineRoot.empty())
            engineRoot = FindEngineRoot(std::filesystem::current_path());

        // Optional development fallback for out-of-tree build directories.
#ifdef KBR_SOURCE_DIR
        if (engineRoot.empty())
            engineRoot = FindEngineRoot(std::filesystem::path(KBR_SOURCE_DIR));
#endif

        if (engineRoot.empty())
        {
            throw std::runtime_error(
                "Could not locate the engine content root (expected an "
                "Assets/Shaders directory). Pass --engine-root <path> "
                "to specify it explicitly.");
        }

        spec.EngineRoot = engineRoot;
        if (spec.WorkingDirectory.empty())
            spec.WorkingDirectory = engineRoot;
    }

    return new KerberosEditorApp(spec);
}

}
