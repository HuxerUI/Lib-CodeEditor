#include "transport.h"

#include <windows.h>

#include <stdexcept>
#include <system_error>
#include <type_traits>

namespace huxerui::codeeditor::detail {
namespace {

void Check(BOOL ok) {
  if (!ok) throw std::system_error(static_cast<int>(GetLastError()), std::system_category(), "LSP stdio");
}

struct Handle {
  HANDLE value = nullptr;
  ~Handle() {
    if (value && value != INVALID_HANDLE_VALUE) CloseHandle(value);
  }
};

// Windows passes a single command line. Escape quotes and trailing backslashes using CRT rules.
std::wstring Quote(const std::string& arg) {
  if (arg.find('\0') != std::string::npos) throw std::invalid_argument("NUL in server argument");
  const auto size = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, arg.c_str(), -1, nullptr, 0);
  Check(size > 0);
  std::wstring wide(size, L'\0');
  Check(MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, arg.c_str(), -1, wide.data(), size) > 0);
  wide.pop_back();
  std::wstring quoted = L"\"";
  std::size_t slashes = 0;
  for (const auto ch : wide) {
    if (ch == L'\\') {
      ++slashes;
      continue;
    }
    quoted.append(ch == L'"' ? 2 * slashes + 1 : slashes, L'\\');
    slashes = 0;
    quoted += ch;
  }
  quoted.append(2 * slashes, L'\\');
  return quoted + L'"';
}

struct WindowsProcess final : ServerProcess {
  Handle process, input, output;

  ~WindowsProcess() override { Abort(); }

  std::size_t Read(char* buffer, std::size_t capacity) override {
    DWORD count = 0;
    Check(ReadFile(output.value, buffer, static_cast<DWORD>(capacity), &count, nullptr));
    return count;
  }

  void Write(std::string_view bytes) override {
    while (!bytes.empty()) {
      DWORD count = 0;
      Check(WriteFile(input.value, bytes.data(), static_cast<DWORD>(bytes.size()), &count, nullptr));
      if (!count) throw std::runtime_error("Language server closed stdin");
      bytes.remove_prefix(count);
    }
  }

  void Abort() noexcept override {
    if (process.value && WaitForSingleObject(process.value, 0) == WAIT_TIMEOUT) TerminateProcess(process.value, 1);
  }

  void WaitForExit() override {
    if (WaitForSingleObject(process.value, 2000) != WAIT_OBJECT_0) {
      Abort();
      throw std::runtime_error("Language server did not exit");
    }
  }
};

}  // namespace

std::shared_ptr<ServerProcess> ServerProcess::Launch(const std::string& program, const std::vector<std::string>& args) {
  auto command = Quote(program);
  for (const auto& arg : args) command += L" " + Quote(arg);
  auto server = std::make_shared<WindowsProcess>();
  SECURITY_ATTRIBUTES attributes{sizeof(attributes), nullptr, TRUE};
  Handle in, out, err;
  Check(CreatePipe(&in.value, &server->input.value, &attributes, 0));
  Check(SetHandleInformation(server->input.value, HANDLE_FLAG_INHERIT, 0));
  Check(CreatePipe(&server->output.value, &out.value, &attributes, 0));
  Check(SetHandleInformation(server->output.value, HANDLE_FLAG_INHERIT, 0));
  err.value = CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &attributes,
                          OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
  Check(err.value != INVALID_HANDLE_VALUE);

  // Limit inheritance to this server's endpoints so other clients can close their own pipes.
  STARTUPINFOEXW startup{};
  startup.StartupInfo.cb = sizeof(startup);
  startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
  startup.StartupInfo.hStdInput = in.value;
  startup.StartupInfo.hStdOutput = out.value;
  startup.StartupInfo.hStdError = err.value;
  SIZE_T size = 0;
  InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
  std::vector<unsigned char> storage(size);
  startup.lpAttributeList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.data());
  Check(InitializeProcThreadAttributeList(startup.lpAttributeList, 1, 0, &size));
  std::unique_ptr<std::remove_pointer_t<LPPROC_THREAD_ATTRIBUTE_LIST>, decltype(&DeleteProcThreadAttributeList)>
      list(startup.lpAttributeList, DeleteProcThreadAttributeList);
  HANDLE handles[]{in.value, out.value, err.value};
  Check(UpdateProcThreadAttribute(list.get(), 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, handles, sizeof(handles),
                                  nullptr, nullptr));
  PROCESS_INFORMATION info{};
  Check(CreateProcessW(nullptr, command.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT,
                       nullptr, nullptr, &startup.StartupInfo, &info));
  CloseHandle(info.hThread);
  server->process.value = info.hProcess;
  return server;
}

}  // namespace huxerui::codeeditor::detail
