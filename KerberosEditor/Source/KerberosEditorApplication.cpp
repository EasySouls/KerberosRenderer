#include <KerberosEngine.hpp>
#include <EntryPoint.hpp>

#include "EditorLayer.hpp"

#include <stdexcept>
#include <string>
#include <string_view>

namespace Kerberos {

namespace {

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

    // Workaround for the fact that the editor is launched inside CMake's build directory.
    // Derive the executable directory from argv[0] so launching it from another
    // working directory still resolves the engine content and project root.
    const std::filesystem::path exePath = args.Count > 0 && args.Args[0] != nullptr
        ? std::filesystem::absolute(args.Args[0])
        : std::filesystem::current_path();
    const std::filesystem::path exeDir = exePath.parent_path();
    const std::filesystem::path projectRoot = exeDir
        .parent_path()
        .parent_path()
        .parent_path()
        .parent_path()
        .parent_path()
        .append("KerberosEditor");

    spec.WorkingDirectory = projectRoot;
    spec.EngineRoot = projectRoot;

    return new KerberosEditorApp(spec);
}

}
