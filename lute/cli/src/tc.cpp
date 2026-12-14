#include "lute/tc.h"

#include "lute/configresolver.h"
#include "lute/result.h"
#include "lute/tcmoduleresolver.h"

#include "Luau/BuiltinDefinitions.h"
#include "Luau/Error.h"
#include "Luau/FileUtils.h"
#include "Luau/Frontend.h"
#include "Luau/LuauConfig.h"
#include "Luau/VecDeque.h"

#include <algorithm>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <string_view>
#include <thread>

static void report(const char* name, const Luau::Location& loc, const char* type, const char* message, LuteReporter& reporter)
{
    // fprintf(stderr, "%s(%d,%d): %s: %s\n", name, loc.begin.line + 1, loc.begin.column + 1, type, message);
    int columnEnd = (loc.begin.line == loc.end.line) ? loc.end.column : 100;

    // Use stdout to match luacheck behavior
    reporter.formatOutput("%s:%d:%d-%d: (W0) %s: %s\n", name, loc.begin.line + 1, loc.begin.column + 1, columnEnd, type, message);
}

static void reportError(const Luau::Frontend& frontend, const Luau::TypeError& error, LuteReporter& reporter)
{
    std::string humanReadableName = frontend.fileResolver->getHumanReadableModuleName(error.moduleName);

    if (const Luau::SyntaxError* syntaxError = Luau::get_if<Luau::SyntaxError>(&error.data))
        report(humanReadableName.c_str(), error.location, "SyntaxError", syntaxError->message.c_str(), reporter);
    else
        report(
            humanReadableName.c_str(),
            error.location,
            "TypeError",
            Luau::toString(error, Luau::TypeErrorToStringOptions{frontend.fileResolver}).c_str(),
            reporter
        );
}

static void reportWarning(const char* name, const Luau::LintWarning& warning, LuteReporter& reporter)
{
    report(name, warning.location, Luau::LintWarning::getName(warning.code), warning.text.c_str(), reporter);
}

static bool reportModuleResult(Luau::Frontend& frontend, const Luau::ModuleName& name, LuteReporter& reporter)
{
    std::optional<Luau::CheckResult> cr = frontend.getCheckResult(name, false);

    if (!cr)
    {
        reporter.formatError("Failed to find result for %s\n", name.c_str());
        return false;
    }

    if (!frontend.getSourceModule(name))
    {
        reporter.formatError("Error opening %s\n", name.c_str());
        return false;
    }

    for (auto& error : cr->errors)
        reportError(frontend, error, reporter);

    std::string humanReadableName = frontend.fileResolver->getHumanReadableModuleName(name);
    for (auto& error : cr->lintResult.errors)
        reportWarning(humanReadableName.c_str(), error, reporter);
    for (auto& warning : cr->lintResult.warnings)
        reportWarning(humanReadableName.c_str(), warning, reporter);

    return cr->errors.empty() && cr->lintResult.errors.empty();
}

static std::string getExtension(const std::string& path)
{
    size_t dot = path.find_last_of(".\\/");

    if (dot == std::string::npos || path[dot] != '.')
        return "";

    return path.substr(dot);
}

std::vector<std::string> processSourceFiles(const std::vector<std::string>& sourceFilesInput)
{
    std::vector<std::string> files;

    for (const auto& path : sourceFilesInput)
    {
        std::string normalized = normalizePath(path);

        if (isDirectory(normalized))
        {
            traverseDirectory(
                normalized,
                [&](const std::string& name)
                {
                    std::string ext = getExtension(name);

                    if (ext == ".lua" || ext == ".luau")
                        files.push_back(name);
                }
            );
        }
        else
        {
            files.push_back(normalized);
        }
    }


    return files;
}

struct DefinitionEntry
{
    std::string name;
    std::string path;

    DefinitionEntry(std::string name, std::string path)
        : name(std::move(name))
        , path(std::move(path))
    {
    }
};

// Gitignore-style globs, matching lute/cli/commands/lib/parseIgnores.luau.
struct GlobPattern
{
    enum class PieceKind
    {
        Any,     // **
        Segment, // *
        Char,    // ?
        Lit,
    };

    struct Piece
    {
        PieceKind kind;
        char lit = 0;
    };

    std::vector<Piece> pieces;
    bool endAnchored = true;
    bool matchAnywhere = false;
    bool onlyDirectories = false;
};

struct IgnoreData
{
    std::string root;
    std::vector<GlobPattern> ignores;
    std::vector<GlobPattern> whitelists;
};

struct CheckConfig
{
    std::vector<DefinitionEntry> definitions;
    std::optional<IgnoreData> ignores;
};

static std::string trimCopy(std::string_view text)
{
    auto isSpace = [](unsigned char c)
    {
        return c == ' ' || c == '\t' || c == '\n' || c == '\v' || c == '\f' || c == '\r';
    };

    size_t begin = 0;
    while (begin < text.size() && isSpace(static_cast<unsigned char>(text[begin])))
        begin++;

    size_t end = text.size();
    while (end > begin && isSpace(static_cast<unsigned char>(text[end - 1])))
        end--;

    return std::string(text.substr(begin, end - begin));
}

static std::string absolutePath(const std::string& path)
{
    std::string normalized = normalizePath(path);
    if (isAbsolutePath(normalized))
        return normalized;

    if (std::optional<std::string> cwd = getCurrentWorkingDirectory())
        return normalizePath(joinPaths(*cwd, normalized));

    return normalized;
}

static std::vector<std::string> pathComponents(const std::string& normalized)
{
    std::vector<std::string> parts;
    std::string current;

    for (char c : normalized)
    {
        if (c == '/')
        {
            if (!current.empty() && current != ".")
                parts.push_back(std::move(current));
            current.clear();
        }
        else
        {
            current.push_back(c);
        }
    }

    if (!current.empty() && current != ".")
        parts.push_back(std::move(current));

    return parts;
}

static std::string relativeTo(const std::string& fromDir, const std::string& toPath)
{
    const std::vector<std::string> from = pathComponents(absolutePath(fromDir));
    const std::vector<std::string> to = pathComponents(absolutePath(toPath));

    size_t common = 0;
    while (common < from.size() && common < to.size() && from[common] == to[common])
        common++;

    std::string relative;
    for (size_t i = common; i < from.size(); i++)
    {
        if (!relative.empty())
            relative += '/';
        relative += "..";
    }

    for (size_t i = common; i < to.size(); i++)
    {
        if (!relative.empty())
            relative += '/';
        relative += to[i];
    }

    if (relative.empty())
        return ".";

    return relative;
}

static GlobPattern parseGlob(std::string glob)
{
    GlobPattern pattern;

    if (!glob.empty() && (glob.back() == '/' || glob.back() == '\\'))
    {
        pattern.onlyDirectories = true;
        glob.pop_back();
    }

    const bool hasSlash = glob.find_first_of("\\/") != std::string::npos;
    size_t idx = 0;
    if (hasSlash)
    {
        if (glob.size() >= 2 && glob[0] == '.' && (glob[1] == '/' || glob[1] == '\\'))
            idx = 2;
        else if (!glob.empty() && (glob[0] == '/' || glob[0] == '\\' || glob[0] == '.'))
            idx = 1;
    }
    else
    {
        pattern.matchAnywhere = true;
    }

    pattern.endAnchored = glob.size() < 2 || glob[glob.size() - 2] != '*' || glob[glob.size() - 1] != '*';

    auto add = [&pattern](GlobPattern::PieceKind kind, char lit = 0)
    {
        pattern.pieces.push_back(GlobPattern::Piece{kind, lit});
    };

    while (idx < glob.size())
    {
        const char c = glob[idx];
        if (c == '*')
        {
            if (idx + 1 < glob.size() && glob[idx + 1] == '*')
            {
                const bool slashAfter = idx + 2 < glob.size() && (glob[idx + 2] == '/' || glob[idx + 2] == '\\');
                if (idx == 0 && slashAfter && pattern.matchAnywhere)
                {
                    idx += 2;
                    continue;
                }

                add(GlobPattern::PieceKind::Any);
                idx += slashAfter ? 3 : 2;
            }
            else
            {
                add(GlobPattern::PieceKind::Segment);
                idx++;
            }
        }
        else if (c == '?')
        {
            add(GlobPattern::PieceKind::Char);
            idx++;
        }
        else if (c == '/' || c == '\\')
        {
            add(GlobPattern::PieceKind::Lit, '/');
            idx++;
        }
        else
        {
            add(GlobPattern::PieceKind::Lit, c);
            idx++;
        }
    }

    return pattern;
}

static bool matchFrom(const std::vector<GlobPattern::Piece>& pieces, size_t pieceIndex, std::string_view text, size_t textIndex, bool endAnchored)
{
    if (pieceIndex == pieces.size())
        return !endAnchored || textIndex == text.size();

    const GlobPattern::Piece& piece = pieces[pieceIndex];
    switch (piece.kind)
    {
    case GlobPattern::PieceKind::Any:
        for (size_t k = text.size() + 1; k-- > textIndex;)
        {
            if (matchFrom(pieces, pieceIndex + 1, text, k, endAnchored))
                return true;
        }
        return false;
    case GlobPattern::PieceKind::Segment:
    {
        size_t end = textIndex;
        while (end < text.size() && text[end] != '/')
            end++;

        for (size_t k = end + 1; k-- > textIndex;)
        {
            if (matchFrom(pieces, pieceIndex + 1, text, k, endAnchored))
                return true;
        }
        return false;
    }
    case GlobPattern::PieceKind::Char:
        if (textIndex < text.size() && text[textIndex] != '/')
            return matchFrom(pieces, pieceIndex + 1, text, textIndex + 1, endAnchored);
        return false;
    case GlobPattern::PieceKind::Lit:
        if (textIndex < text.size() && text[textIndex] == piece.lit)
            return matchFrom(pieces, pieceIndex + 1, text, textIndex + 1, endAnchored);
        return false;
    }

    return false;
}

static bool matchAt(const GlobPattern& glob, std::string_view text, size_t start)
{
    return matchFrom(glob.pieces, 0, text, start, glob.endAnchored);
}

static bool matchesGlob(const GlobPattern& glob, std::string_view path, bool isDirectory)
{
    if (glob.onlyDirectories && !isDirectory)
        return false;

    if (matchAt(glob, path, 0))
        return true;

    if (!glob.matchAnywhere)
        return false;

    for (size_t i = 0; i < path.size(); i++)
    {
        if (path[i] == '/' && matchAt(glob, path, i + 1))
            return true;
    }

    return false;
}

static IgnoreData parseIgnoreLines(std::string root, const std::vector<std::string>& lines)
{
    IgnoreData data;
    data.root = std::move(root);

    for (const std::string& raw : lines)
    {
        std::string line = trimCopy(raw);
        if (line.empty() || line[0] == '#')
            continue;

        const bool whitelist = line[0] == '!';
        if (whitelist)
            line.erase(line.begin());

        GlobPattern glob = parseGlob(std::move(line));
        if (whitelist)
            data.whitelists.push_back(std::move(glob));
        else
            data.ignores.push_back(std::move(glob));
    }

    return data;
}

static bool isIgnored(const IgnoreData& ignoreData, const std::string& filepath, bool isDirectory)
{
    const std::string relative = relativeTo(ignoreData.root, filepath);
    bool ignored = false;

    for (const GlobPattern& ignore : ignoreData.ignores)
    {
        if (matchesGlob(ignore, relative, isDirectory))
        {
            ignored = true;
            break;
        }
    }

    if (!ignored)
        return false;

    for (const GlobPattern& whitelist : ignoreData.whitelists)
    {
        if (matchesGlob(whitelist, relative, isDirectory))
            return false;
    }

    return true;
}

static std::vector<std::string> filterIgnored(const std::vector<std::string>& files, const IgnoreData& ignoreData)
{
    if (ignoreData.ignores.empty())
        return files;

    std::vector<std::string> kept;
    kept.reserve(files.size());
    for (const std::string& file : files)
    {
        if (!isIgnored(ignoreData, file, false))
            kept.push_back(file);
    }

    return kept;
}

static Lute::Result<std::vector<std::string>> readIgnorePatterns(const Luau::ConfigValue& value)
{
    using Result = Lute::Result<std::vector<std::string>>;

    const Luau::ConfigTable* ignoresTable = value.get_if<Luau::ConfigTable>();
    if (!ignoresTable)
        return Result::failure("configuration value for key \"lute.check.ignores\" must be an array of filepaths");

    std::vector<std::string> lines(ignoresTable->size());
    std::vector<char> seen(ignoresTable->size(), 0);

    for (const auto& [k, v] : *ignoresTable)
    {
        const double* key = k.get_if<double>();
        if (!key)
            return Result::failure("configuration value for key \"lute.check.ignores\" must be an array");

        const size_t index = static_cast<size_t>(*key);
        if (index < 1 || index > ignoresTable->size() || static_cast<double>(index) != *key)
            return Result::failure("configuration value for key \"lute.check.ignores\" must be an array");

        const std::string* pattern = v.get_if<std::string>();
        if (!pattern)
            return Result::failure("configuration values in \"lute.check.ignores\" must be strings");

        lines[index - 1] = *pattern;
        seen[index - 1] = 1;
    }

    for (char filled : seen)
    {
        if (!filled)
            return Result::failure("configuration value for key \"lute.check.ignores\" must be an array");
    }

    return Result::success(std::move(lines));
}

static Lute::Result<CheckConfig> parseCheckConfig(const Luau::ConfigTable& configTable, const std::string& configDir)
{
    using Result = Lute::Result<CheckConfig>;
    CheckConfig parsed;

    auto* luteValue = configTable.find("lute");
    if (!luteValue)
        return Result::success(std::move(parsed));

    auto* luteTable = luteValue->get_if<Luau::ConfigTable>();
    if (!luteTable)
        return Result::failure("configuration value for key \"lute\" must be a table");

    auto* checkValue = luteTable->find("check");
    if (!checkValue)
        return Result::success(std::move(parsed));

    auto* checkTable = checkValue->get_if<Luau::ConfigTable>();
    if (!checkTable)
        return Result::failure("configuration value for key \"lute.check\" must be a table");

    if (auto* defsValue = checkTable->find("definitions"))
    {
        auto* defsTable = defsValue->get_if<Luau::ConfigTable>();
        if (!defsTable)
            return Result::failure("configuration value for key \"lute.check.definitions\" must be a table");

        for (const auto& [k, v] : *defsTable)
        {
            const std::string* key = k.get_if<std::string>();
            if (!key)
                return Result::failure("configuration keys in \"lute.check.definitions\" must be strings");

            const std::string* value = v.get_if<std::string>();
            if (!value)
                return Result::failure("configuration values in \"lute.check.definitions\" must be strings (file paths)");

            parsed.definitions.emplace_back(*key, normalizePath(joinPaths(configDir, *value)));
        }
    }

    if (auto* ignoresValue = checkTable->find("ignores"))
    {
        Lute::Result<std::vector<std::string>> patterns = readIgnorePatterns(*ignoresValue);
        if (!patterns.ok())
            return Result::failure(patterns.error());

        parsed.ignores = parseIgnoreLines(configDir, patterns.value());
    }

    return Result::success(std::move(parsed));
}

// nullopt means the file was missing. A failure means the file was read and rejected.
static Lute::Result<std::optional<CheckConfig>> readCheckConfigFile(const std::string& path, const std::string& configDir)
{
    using Result = Lute::Result<std::optional<CheckConfig>>;

    std::optional<std::string> contents = readFile(path);
    if (!contents)
        return Result::success(std::nullopt);

    std::string parseError;
    std::optional<Luau::ConfigTable> configTable = Luau::extractConfig(*contents, {}, &parseError);
    if (!configTable)
        return Result::failure(std::move(parseError));

    Lute::Result<CheckConfig> parsed = parseCheckConfig(*configTable, configDir);
    if (!parsed.ok())
        return Result::failure(parsed.error());

    return Result::success(std::optional<CheckConfig>(parsed.value()));
}

static Lute::Result<CheckConfig> loadCheckConfig(const std::optional<std::string>& configPathOverride)
{
    using Result = Lute::Result<CheckConfig>;

    CheckConfig merged;
    bool haveDefinitions = false;
    bool haveIgnores = false;

    auto absorb = [&](const CheckConfig& parsed)
    {
        if (!haveDefinitions && !parsed.definitions.empty())
        {
            merged.definitions = parsed.definitions;
            haveDefinitions = true;
        }
        if (!haveIgnores && parsed.ignores.has_value())
        {
            merged.ignores = parsed.ignores;
            haveIgnores = true;
        }
    };

    if (configPathOverride)
    {
        std::optional<std::string> configDir = getParentPath(*configPathOverride);
        Lute::Result<std::optional<CheckConfig>> read = readCheckConfigFile(*configPathOverride, configDir.value_or(""));
        if (!read.ok())
            return Result::failure(read.error());
        if (read.value())
            absorb(*read.value());

        return Result::success(std::move(merged));
    }

    for (auto dir = getCurrentWorkingDirectory(); dir; dir = getParentPath(*dir))
    {
        std::string candidate = joinPaths(*dir, Luau::kLuauConfigName);
        if (!isFile(candidate))
            continue;

        Lute::Result<std::optional<CheckConfig>> read = readCheckConfigFile(candidate, *dir);
        if (!read.ok())
            return Result::failure(read.error());
        if (read.value())
            absorb(*read.value());
        if (haveDefinitions && haveIgnores)
            break;
    }

    return Result::success(std::move(merged));
}

static int loadDefinitions(const std::vector<DefinitionEntry>& entries, Luau::Frontend& frontend, LuteReporter& reporter)
{
    int failures = 0;

    for (const DefinitionEntry& entry : entries)
    {
        if (!isFile(entry.path))
        {
            reporter.formatError("Error: Definition file not found: %s\n", entry.path.c_str());
            failures++;
            continue;
        }

        std::optional<std::string> source = readFile(entry.path);
        if (!source)
        {
            reporter.formatError("Error: Failed to read definition file: %s\n", entry.path.c_str());
            failures++;
            continue;
        }

        std::string packageName = "@definitions/" + entry.name;

        Luau::LoadDefinitionFileResult result =
            frontend.loadDefinitionFile(frontend.globals, frontend.globals.globalScope, *source, packageName, false);

        if (!result.success)
        {
            reporter.formatError("Error: Failed to load definition file: %s\n", entry.path.c_str());

            for (const auto& parseError : result.parseResult.errors)
            {
                reporter.formatError(
                    "  %s:%d:%d: %s\n",
                    entry.path.c_str(),
                    parseError.getLocation().begin.line + 1,
                    parseError.getLocation().begin.column + 1,
                    parseError.getMessage().c_str()
                );
            }

            if (result.module)
            {
                for (const auto& error : result.module->errors)
                {
                    reporter.formatError(
                        "  %s:%d:%d: %s\n",
                        entry.path.c_str(),
                        error.location.begin.line + 1,
                        error.location.begin.column + 1,
                        Luau::toString(error).c_str()
                    );
                }
            }

            failures++;
        }
    }

    return failures;
}

static int loadTypeDefinitions(const std::vector<DefinitionEntry>& entries, Luau::Frontend& frontend, LuteReporter& reporter)
{
    if (!entries.empty())
    {
        if (int defFailures = loadDefinitions(entries, frontend, reporter); defFailures > 0)
            return 1;
    }

    return 0;
}

struct TaskScheduler
{
    explicit TaskScheduler(unsigned int threadCount)
        : threadCount(threadCount)
    {
        for (unsigned int i = 0; i < threadCount; i++)
        {
            workers.emplace_back(
                [this]
                {
                    workerFunction();
                }
            );
        }
    }

    ~TaskScheduler()
    {
        for (unsigned int i = 0; i < threadCount; i++)
            push({});

        for (std::thread& worker : workers)
            worker.join();
    }

    TaskScheduler(const TaskScheduler&) = delete;
    TaskScheduler& operator=(const TaskScheduler&) = delete;

    std::function<void()> pop()
    {
        std::unique_lock guard(mtx);

        cv.wait(
            guard,
            [this]
            {
                return !tasks.empty();
            }
        );

        std::function<void()> task = std::move(tasks.front());
        tasks.pop_front();
        return task;
    }

    void push(std::function<void()> task)
    {
        {
            std::unique_lock guard(mtx);
            tasks.emplace_back(std::move(task));
        }

        cv.notify_one();
    }

    static unsigned int getThreadCount()
    {
        return std::max(std::thread::hardware_concurrency(), 1u);
    }

private:
    void workerFunction()
    {
        while (std::function<void()> task = pop())
            task();
    }

    unsigned int threadCount = 1;
    std::mutex mtx;
    std::condition_variable cv;
    std::vector<std::thread> workers;
    Luau::VecDeque<std::function<void()>> tasks;
};

int typecheck(
    const std::vector<std::string>& sourceFilesInput,
    LuteReporter& reporter,
    std::optional<std::string> configPathOverride,
    std::optional<unsigned int> threadCount
)
{
    std::vector<std::string> sourceFiles = processSourceFiles(sourceFilesInput);

    if (sourceFiles.empty())
    {
        reporter.reportError("Error: lute check expects a file to type check.\n\n");
        return 1;
    }

    Lute::Result<CheckConfig> settings = loadCheckConfig(configPathOverride);
    if (!settings.ok())
    {
        reporter.formatError("%s\n", settings.error().c_str());
        return 1;
    }

    if (settings.value().ignores)
        sourceFiles = filterIgnored(sourceFiles, *settings.value().ignores);

    Luau::Mode mode = Luau::Mode::Strict;
    std::string basePath = "";

    Luau::FrontendOptions frontendOptions;

    Luau::LuteTypeCheckModuleResolver fileResolver{reporter};
    Luau::LuteConfigResolver configResolver(mode);
    Luau::Frontend frontend(Luau::SolverMode::New, &fileResolver, &configResolver, frontendOptions);

    Luau::registerBuiltinGlobals(frontend, frontend.globals);
    int definitionFailures = loadTypeDefinitions(settings.value().definitions, frontend, reporter);
    Luau::freeze(frontend.globals.globalTypes);

    if (definitionFailures > 0)
        return 1;

    if (sourceFiles.empty())
        return 0;

    for (const std::string& path : sourceFiles)
        frontend.queueModuleCheck(path);

    std::vector<Luau::ModuleName> checkedModules;
    try
    {
        TaskScheduler scheduler{threadCount.value_or(std::min(TaskScheduler::getThreadCount(), 8u))};

        checkedModules = frontend.checkQueuedModules(
            std::nullopt,
            [&](std::vector<std::function<void()>> tasks)
            {
                for (auto& task : tasks)
                    scheduler.push(std::move(task));
            }
        );
    }
    catch (const Luau::InternalCompilerError& ice)
    {
        Luau::Location location = ice.location ? *ice.location : Luau::Location();

        std::string moduleName = ice.moduleName ? *ice.moduleName : "<unknown module>";
        std::string humanReadableName = frontend.fileResolver->getHumanReadableModuleName(moduleName);

        Luau::TypeError error(location, moduleName, Luau::InternalError{ice.message});
        report(
            humanReadableName.c_str(),
            location,
            "InternalCompilerError",
            Luau::toString(error, Luau::TypeErrorToStringOptions{frontend.fileResolver}).c_str(),
            reporter
        );
        return 1;
    }

    int failed = 0;

    for (const Luau::ModuleName& name : checkedModules)
        failed += !reportModuleResult(frontend, name, reporter);

    if (!configResolver.configErrors.empty())
    {
        failed += int(configResolver.configErrors.size());

        for (const auto& pair : configResolver.configErrors)
            reporter.formatError("%s: %s\n", pair.first.c_str(), pair.second.c_str());
    }

    return failed ? 1 : 0;
}
