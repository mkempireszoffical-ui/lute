#include "lute/fileutils.h"
#include "lute/tc.h"

#include "Luau/FileUtils.h"

#include <optional>
#include <string>
#include <vector>

#include "doctest.h"
#include "lutefixture.h"
#include "luteprojectroot.h"

#ifdef _WIN32
#include <direct.h>
#else
#include <unistd.h>
#endif

namespace
{

std::string joinMessages(const std::vector<std::string>& messages)
{
    std::string joined;
    for (const std::string& message : messages)
        joined += message;
    return joined;
}

class WorkingDirectoryGuard
{
public:
    explicit WorkingDirectoryGuard(const std::string& directory)
        : previous(getCurrentWorkingDirectory())
    {
        REQUIRE(previous);
        REQUIRE(changeDirectory(directory));
    }

    ~WorkingDirectoryGuard()
    {
        if (previous)
            changeDirectory(*previous);
    }

    WorkingDirectoryGuard(const WorkingDirectoryGuard&) = delete;
    WorkingDirectoryGuard& operator=(const WorkingDirectoryGuard&) = delete;

private:
    static bool changeDirectory(const std::string& directory)
    {
#ifdef _WIN32
        return _chdir(directory.c_str()) == 0;
#else
        return chdir(directory.c_str()) == 0;
#endif
    }

    std::optional<std::string> previous;
};

} // namespace

TEST_CASE_FIXTURE(LuteFixture, "typecheck_uses_new_solver")
{
    std::string luteProjectRoot = getLuteProjectRootAbsolute();
    std::string testFilePath = joinPaths(luteProjectRoot, "tests/src/staticrequires/newsolver.luau");

    auto result = typecheck({testFilePath}, getReporter());
    CHECK(result == 0);
}

TEST_CASE_FIXTURE(LuteFixture, "typecheck_all_builtins")
{
    std::string luteProjectRoot = getLuteProjectRootAbsolute();
    std::string testFilePath = joinPaths(luteProjectRoot, "tests/src/typecheck/all_builtins.luau");

    auto result = typecheck({testFilePath}, getReporter());
    CHECK(result == 0);
}

TEST_CASE_FIXTURE(LuteFixture, "typecheck_user_code_doesnt_pass_with_batteries")
{
    std::string luteProjectRoot = getLuteProjectRootAbsolute();
    std::string testFilePath = joinPaths(luteProjectRoot, "tests/src/typecheck/batteries_failure.luau");

    auto result = typecheck({testFilePath}, getReporter());
    CHECK(result == 1);
}

TEST_CASE_FIXTURE(LuteFixture, "typecheck_with_definitions_succeeds")
{
    std::string luteProjectRoot = getLuteProjectRootAbsolute();
    std::string testFilePath = joinPaths(luteProjectRoot, "tests/src/typecheck/definitions_success/user_code.luau");
    std::string configPath = joinPaths(luteProjectRoot, "tests/src/typecheck/definitions_success/.config.luau");

    auto result = typecheck({testFilePath}, getReporter(), configPath);
    CHECK(result == 0);
}

TEST_CASE_FIXTURE(LuteFixture, "typecheck_without_definitions_fails")
{
    std::string luteProjectRoot = getLuteProjectRootAbsolute();
    std::string testFilePath = joinPaths(luteProjectRoot, "tests/src/typecheck/definitions_success/user_code.luau");

    auto result = typecheck({testFilePath}, getReporter());
    CHECK(result == 1);
}

TEST_CASE_FIXTURE(LuteFixture, "typecheck_definition_file_not_found")
{
    std::string luteProjectRoot = getLuteProjectRootAbsolute();
    std::string testFilePath = joinPaths(luteProjectRoot, "tests/src/typecheck/definitions_missing/user_code.luau");
    std::string configPath = joinPaths(luteProjectRoot, "tests/src/typecheck/definitions_missing/.config.luau");

    auto result = typecheck({testFilePath}, getReporter(), configPath);
    CHECK(result == 1);
}

TEST_CASE_FIXTURE(LuteFixture, "typecheck_definition_file_parse_error")
{
    std::string luteProjectRoot = getLuteProjectRootAbsolute();
    std::string testFilePath = joinPaths(luteProjectRoot, "tests/src/typecheck/definitions_invalid/user_code.luau");
    std::string configPath = joinPaths(luteProjectRoot, "tests/src/typecheck/definitions_invalid/.config.luau");

    auto result = typecheck({testFilePath}, getReporter(), configPath);
    CHECK(result == 1);
}

TEST_CASE_FIXTURE(LuteFixture, "typecheck_empty_check_config_succeeds")
{
    std::string luteProjectRoot = getLuteProjectRootAbsolute();
    std::string testFilePath = joinPaths(luteProjectRoot, "tests/src/typecheck/definitions_empty_check/user_code.luau");
    std::string configPath = joinPaths(luteProjectRoot, "tests/src/typecheck/definitions_empty_check/.config.luau");

    auto result = typecheck({testFilePath}, getReporter(), configPath);
    CHECK(result == 0);
}

TEST_CASE_FIXTURE(LuteFixture, "typecheck_empty_definitions_succeeds")
{
    std::string luteProjectRoot = getLuteProjectRootAbsolute();
    std::string testFilePath = joinPaths(luteProjectRoot, "tests/src/typecheck/definitions_empty_defs/user_code.luau");
    std::string configPath = joinPaths(luteProjectRoot, "tests/src/typecheck/definitions_empty_defs/.config.luau");

    auto result = typecheck({testFilePath}, getReporter(), configPath);
    CHECK(result == 0);
}

TEST_CASE_FIXTURE(LuteFixture, "typecheck_reports_errors_from_modules_with_shared_dependency")
{
    std::string luteProjectRoot = getLuteProjectRootAbsolute();
    std::string firstPath = joinPaths(luteProjectRoot, "tests/src/typecheck/shared_dependency/first.luau");
    std::string secondPath = joinPaths(luteProjectRoot, "tests/src/typecheck/shared_dependency/second.luau");

    auto result = typecheck({firstPath, secondPath}, getReporter(), std::nullopt, 4);
    CHECK(result == 1);

    const std::vector<std::string>& outputs = getReporter().getOutputs();
    REQUIRE(outputs.size() == 2);
    CHECK(outputs[0].find("first.luau:4:") != std::string::npos);
    CHECK(outputs[1].find("second.luau:4:") != std::string::npos);
}

TEST_CASE_FIXTURE(LuteFixture, "typecheck_reports_imported_type_in_error")
{
    std::string luteProjectRoot = getLuteProjectRootAbsolute();
    std::string testFilePath = joinPaths(luteProjectRoot, "tests/src/typecheck/imported_type_error/user_code.luau");

    auto result = typecheck({testFilePath}, getReporter());
    CHECK(result == 1);

    const std::vector<std::string>& outputs = getReporter().getOutputs();
    REQUIRE(outputs.size() == 1);
    CHECK(outputs[0].find("user_code.luau:4:9-13: (W0) TypeError: Expected this to be 'string', but got 'Point'") != std::string::npos);
}

TEST_CASE_FIXTURE(LuteFixture, "typecheck_ignores_configured_globs")
{
    std::string luteProjectRoot = getLuteProjectRootAbsolute();
    std::string directory = joinPaths(luteProjectRoot, "tests/src/typecheck/ignores_globs");
    std::string configPath = joinPaths(directory, ".config.luau");
    // Created at runtime so `lute test snapshots` does not treat it as a snapshot source.
    std::string snapFile = joinPaths(directory, "sample.snap.luau");
    REQUIRE(Lute::writeFile(snapFile, "local value: number = \"nope\"\nassert(value == 1)\n"));
    struct SnapCleanup
    {
        std::string path;
        ~SnapCleanup()
        {
            Lute::removeFile(path);
        }
    } cleanup{snapFile};

    auto result = typecheck({directory}, getReporter(), configPath);
    CHECK(result == 1);

    std::string outputs = joinMessages(getReporter().getOutputs());
    CHECK(outputs.find("bad.luau") != std::string::npos);
    CHECK(outputs.find("types.d.luau") == std::string::npos);
    CHECK(outputs.find("sample.snap.luau") == std::string::npos);
    CHECK(outputs.find("ok.luau") == std::string::npos);
}

TEST_CASE_FIXTURE(LuteFixture, "typecheck_ignores_explicit_file")
{
    std::string luteProjectRoot = getLuteProjectRootAbsolute();
    std::string directory = joinPaths(luteProjectRoot, "tests/src/typecheck/ignores_globs");
    std::string ignored = joinPaths(directory, "types.d.luau");
    std::string configPath = joinPaths(directory, ".config.luau");

    auto result = typecheck({ignored}, getReporter(), configPath);
    CHECK(result == 0);
    CHECK(getReporter().getOutputs().empty());
    CHECK(getReporter().getErrors().empty());
}

TEST_CASE_FIXTURE(LuteFixture, "typecheck_ignores_directory_glob")
{
    std::string luteProjectRoot = getLuteProjectRootAbsolute();
    std::string directory = joinPaths(luteProjectRoot, "tests/src/typecheck/ignores_directory");
    std::string configPath = joinPaths(directory, ".config.luau");

    auto result = typecheck({directory}, getReporter(), configPath);
    CHECK(result == 1);

    std::string outputs = joinMessages(getReporter().getOutputs());
    CHECK(outputs.find("top.luau") != std::string::npos);
    CHECK(outputs.find("deep.luau") == std::string::npos);
}

TEST_CASE_FIXTURE(LuteFixture, "typecheck_ignores_invalid_type")
{
    std::string luteProjectRoot = getLuteProjectRootAbsolute();
    std::string directory = joinPaths(luteProjectRoot, "tests/src/typecheck/ignores_invalid_type");
    std::string configPath = joinPaths(directory, ".config.luau");

    auto result = typecheck({joinPaths(directory, "bad.luau")}, getReporter(), configPath);
    CHECK(result == 1);
    CHECK(joinMessages(getReporter().getErrors()).find("lute.check.ignores\" must be an array of filepaths") != std::string::npos);
    CHECK(joinMessages(getReporter().getOutputs()).find("TypeError") == std::string::npos);
}

TEST_CASE_FIXTURE(LuteFixture, "typecheck_ignores_invalid_entry")
{
    std::string luteProjectRoot = getLuteProjectRootAbsolute();
    std::string directory = joinPaths(luteProjectRoot, "tests/src/typecheck/ignores_invalid_entry");
    std::string configPath = joinPaths(directory, ".config.luau");

    auto result = typecheck({joinPaths(directory, "bad.luau")}, getReporter(), configPath);
    CHECK(result == 1);
    CHECK(joinMessages(getReporter().getErrors()).find("lute.check.ignores\" must be strings") != std::string::npos);
    CHECK(joinMessages(getReporter().getOutputs()).find("TypeError") == std::string::npos);
}

TEST_CASE_FIXTURE(LuteFixture, "typecheck_ignores_invalid_shape")
{
    std::string luteProjectRoot = getLuteProjectRootAbsolute();
    std::string directory = joinPaths(luteProjectRoot, "tests/src/typecheck/ignores_invalid_shape");
    std::string configPath = joinPaths(directory, ".config.luau");

    auto result = typecheck({joinPaths(directory, "bad.luau")}, getReporter(), configPath);
    CHECK(result == 1);
    CHECK(joinMessages(getReporter().getErrors()).find("lute.check.ignores\" must be an array") != std::string::npos);
    CHECK(joinMessages(getReporter().getOutputs()).find("TypeError") == std::string::npos);
}

TEST_CASE_FIXTURE(LuteFixture, "typecheck_ignores_with_definitions")
{
    std::string luteProjectRoot = getLuteProjectRootAbsolute();
    std::string directory = joinPaths(luteProjectRoot, "tests/src/typecheck/ignores_with_definitions");
    std::string configPath = joinPaths(directory, ".config.luau");

    auto result = typecheck({joinPaths(directory, "user_code.luau"), joinPaths(directory, "broken.d.luau")}, getReporter(), configPath);
    CHECK(result == 0);
    CHECK(getReporter().getOutputs().empty());
    CHECK(getReporter().getErrors().empty());
}

TEST_CASE_FIXTURE(LuteFixture, "typecheck_ignores_from_ancestor_config")
{
    std::string luteProjectRoot = getLuteProjectRootAbsolute();
    std::string directory = joinPaths(luteProjectRoot, "tests/src/typecheck/ignores_ancestor/child");
    WorkingDirectoryGuard guard(directory);

    auto result = typecheck({joinPaths(directory, "bad.luau"), joinPaths(directory, "kept.luau")}, getReporter());
    CHECK(result == 1);

    std::string outputs = joinMessages(getReporter().getOutputs());
    CHECK(outputs.find("kept.luau") != std::string::npos);
    CHECK(outputs.find("bad.luau") == std::string::npos);
}

TEST_CASE_FIXTURE(LuteFixture, "typecheck_ignores_nearest_config_wins")
{
    std::string luteProjectRoot = getLuteProjectRootAbsolute();
    std::string directory = joinPaths(luteProjectRoot, "tests/src/typecheck/ignores_nearest/child");
    WorkingDirectoryGuard guard(directory);

    auto result = typecheck({joinPaths(directory, "bad.luau"), joinPaths(directory, "kept.luau")}, getReporter());
    CHECK(result == 1);

    std::string outputs = joinMessages(getReporter().getOutputs());
    CHECK(outputs.find("kept.luau") != std::string::npos);
    CHECK(outputs.find("bad.luau") == std::string::npos);
}

TEST_CASE_FIXTURE(LuteFixture, "typecheck_empty_ignores_do_not_fall_through")
{
    std::string luteProjectRoot = getLuteProjectRootAbsolute();
    std::string directory = joinPaths(luteProjectRoot, "tests/src/typecheck/ignores_empty/child");
    WorkingDirectoryGuard guard(directory);

    auto result = typecheck({joinPaths(directory, "bad.luau")}, getReporter());
    CHECK(result == 1);
    CHECK(joinMessages(getReporter().getOutputs()).find("bad.luau") != std::string::npos);
}

TEST_CASE_FIXTURE(LuteFixture, "typecheck_ignores_do_not_skip_required_modules")
{
    std::string luteProjectRoot = getLuteProjectRootAbsolute();
    std::string directory = joinPaths(luteProjectRoot, "tests/src/typecheck/ignores_dependency");
    std::string configPath = joinPaths(directory, ".config.luau");

    auto result = typecheck({joinPaths(directory, "main.luau"), joinPaths(directory, "bad.luau")}, getReporter(), configPath);
    CHECK(result == 1);
    CHECK(joinMessages(getReporter().getOutputs()).find("bad.luau") != std::string::npos);
}

TEST_CASE_FIXTURE(LuteFixture, "typecheck_ignores_negation")
{
    std::string luteProjectRoot = getLuteProjectRootAbsolute();
    std::string directory = joinPaths(luteProjectRoot, "tests/src/typecheck/ignores_negation");
    std::string configPath = joinPaths(directory, ".config.luau");

    auto result = typecheck({joinPaths(directory, "kept.luau"), joinPaths(directory, "skipped.luau")}, getReporter(), configPath);
    CHECK(result == 1);

    std::string outputs = joinMessages(getReporter().getOutputs());
    CHECK(outputs.find("kept.luau") != std::string::npos);
    CHECK(outputs.find("skipped.luau") == std::string::npos);
}
