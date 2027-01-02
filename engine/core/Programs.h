#pragma once

#include <string>
#include <vector>

// Other programs, and this one among them, the same on Windows as everywhere else.
namespace orange::programs {

#ifdef _WIN32
inline constexpr const char* kSuffix = ".exe";
inline constexpr char kPathSeparator = ';';
#else
inline constexpr const char* kSuffix = "";
inline constexpr char kPathSeparator = ':';
#endif

// Starts a program with these words after its name, which has to be a whole path. What it prints goes to the file log if
// there is one. Gives its id, or 0 and the reason.
int start(const std::vector<std::string>& words, const std::string& log, std::string& trouble);

// Only for programs started here, and only once after they ended. The code is -1 after a crash.
bool ended(int id, int* code = nullptr);
int wait(int id);
void stop(int id);  // At once. It still has to be waited for.

// Runs a line of the shell to its end, and gives what it printed.
bool run(const std::string& line, std::string& output);

int self();
bool running(int id);         // Any program.
std::string mark(int id);     // Tells it from others that had or will have the same id. Empty if there is no telling.
bool canRun(const std::string& file);
std::string home();           // The folder of the user, or nothing.
void setVariable(const char* name, const std::string& value);  // For this program and what it starts. Nothing takes it away.

}  // namespace orange::programs
