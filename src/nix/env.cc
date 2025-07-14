#include <unordered_set>
#include <queue>
#include <sstream>

#include "nix/cmd/command.hh"
#include "nix/expr/eval.hh"
#include "run.hh"
#include "nix/util/strings.hh"
#include "nix/util/executable-path.hh"
#include "nix/util/json-utils.hh"
#include "nix/main/common-args.hh"

using namespace nix;

struct CmdEnv : NixMultiCommand
{
    CmdEnv()
        : NixMultiCommand("env", RegisterCommand::getCommandsFor({"env"}))
    {
    }

    std::string description() override
    {
        return "manipulate the process environment";
    }

    Category category() override
    {
        return catUtility;
    }
};

static auto rCmdEnv = registerCommand<CmdEnv>("env");

struct CmdShell : InstallablesCommand, MixEnvironment
{

    using InstallablesCommand::run;

    std::vector<std::string> command = {getEnv("SHELL").value_or("bash")};

    CmdShell()
    {
        addFlag({
            .longName = "command",
            .shortName = 'c',
            .description = "Command and arguments to be executed, defaulting to `$SHELL`",
            .labels = {"command", "args"},
            .handler = {[&](std::vector<std::string> ss) {
                if (ss.empty())
                    throw UsageError("--command requires at least one argument");
                command = ss;
            }},
        });
    }

    std::string description() override
    {
        return "run a shell in which the specified packages are available";
    }

    std::string doc() override
    {
        return
#include "shell.md"
            ;
    }

    void run(ref<Store> store, Installables && installables) override
    {
        auto state = getEvalState();

        auto outPaths =
            Installable::toStorePaths(getEvalStore(), store, Realise::Outputs, OperateOn::Output, installables);

        std::unordered_set<StorePath> done;
        std::queue<StorePath> todo;
        for (auto & path : outPaths)
            todo.push(path);

        setEnviron();

        std::vector<std::string> pathAdditions;

        while (!todo.empty()) {
            auto path = todo.front();
            todo.pop();
            if (!done.insert(path).second)
                continue;

            auto binDir = state->storeFS->resolveSymlinks(CanonPath(store->printStorePath(path)) / "bin");
            if (!store->isInStore(binDir.abs()))
                throw Error("path '%s' is not in the Nix store", binDir);

            pathAdditions.push_back(binDir.abs());

            auto propPath = state->storeFS->resolveSymlinks(
                CanonPath(store->printStorePath(path)) / "nix-support" / "propagated-user-env-packages");
            if (auto st = state->storeFS->maybeLstat(propPath); st && st->type == SourceAccessor::tRegular) {
                for (auto & p : tokenizeString<Paths>(state->storeFS->readFile(propPath)))
                    todo.push(store->parseStorePath(p));
            }
        }

        // TODO: split losslessly; empty means .
        auto unixPath = ExecutablePath::load();
        unixPath.directories.insert(unixPath.directories.begin(), pathAdditions.begin(), pathAdditions.end());
        auto unixPathString = unixPath.render();
        setEnvOs(OS_STR("PATH"), unixPathString.c_str());

        Strings args;
        for (auto & arg : command)
            args.push_back(arg);

        // Release our references to eval caches to ensure they are persisted to disk, because
        // we are about to exec out of this process without running C++ destructors.
        state->evalCaches.clear();

        execProgramInStore(store, UseLookupPath::Use, *command.begin(), args);
    }
};

static auto rCmdShell = registerCommand2<CmdShell>({"env", "shell"});

struct CmdPrintRuntimeEnv : InstallablesCommand, MixJSON
{
    using InstallablesCommand::run;

    std::string description() override
    {
        return "print shell code that can be sourced to reproduce the runtime environment of specified packages";
    }

    std::string doc() override
    {
        return R"(
# Examples

* Print the runtime environment for GNU Hello:

  ```console
  # nix print-runtime-env nixpkgs#hello
  export PATH="/nix/store/...-hello-2.12.1/bin:$PATH"
  ```

* Get the runtime environment as JSON:

  ```console
  # nix print-runtime-env --json nixpkgs#python3
  {
    "PATH": "/nix/store/...-python3-3.10.0/bin",
    "PYTHONPATH": "/nix/store/...-python3-3.10.0/lib/python3.10/site-packages"
  }
  ```

# Description

`nix print-runtime-env` prints the minimal runtime environment needed to use the
specified packages. Unlike `nix print-dev-env`, this command only includes
environment variables needed at runtime, not build-time dependencies.

The output includes:
- PATH additions for executables
- Library paths (LD_LIBRARY_PATH, DYLD_LIBRARY_PATH)
- Language-specific paths (PYTHONPATH, PERL5LIB, etc.)
- Data and configuration directories
- Other runtime essentials

The output can be sourced in bash to set up the environment, or output as JSON
for processing by other tools.
)";
    }

    Category category() override { return catUtility; }

    void run(ref<Store> store, Installables && installables) override
    {
        auto state = getEvalState();

        auto outPaths =
            Installable::toStorePaths(getEvalStore(), store, Realise::Outputs, OperateOn::Output, installables);

        std::unordered_set<StorePath> done;
        std::queue<StorePath> todo;
        for (auto & path : outPaths)
            todo.push(path);

        // Collect runtime environment modifications
        std::vector<std::string> pathAdditions;
        std::vector<std::string> libPathAdditions;
        std::vector<std::string> pkgConfigPathAdditions;
        std::vector<std::string> pythonPathAdditions;
        std::vector<std::string> perlLibAdditions;
        std::vector<std::string> dataPathAdditions;

        while (!todo.empty()) {
            auto path = todo.front();
            todo.pop();
            if (!done.insert(path).second)
                continue;

            auto pathStr = store->printStorePath(path);

            // Check for bin directory
            auto binDir = state->storeFS->resolveSymlinks(CanonPath(pathStr) / "bin");
            if (state->storeFS->maybeLstat(binDir))
                pathAdditions.push_back(binDir.abs());

            // Check for lib directory
            auto libDir = state->storeFS->resolveSymlinks(CanonPath(pathStr) / "lib");
            if (state->storeFS->maybeLstat(libDir))
                libPathAdditions.push_back(libDir.abs());

            // Check for pkg-config directories
            auto pkgConfigDir = state->storeFS->resolveSymlinks(CanonPath(pathStr) / "lib" / "pkgconfig");
            if (state->storeFS->maybeLstat(pkgConfigDir))
                pkgConfigPathAdditions.push_back(pkgConfigDir.abs());
            
            auto pkgConfigDir2 = state->storeFS->resolveSymlinks(CanonPath(pathStr) / "share" / "pkgconfig");
            if (state->storeFS->maybeLstat(pkgConfigDir2))
                pkgConfigPathAdditions.push_back(pkgConfigDir2.abs());

            // Check for Python site-packages
            auto pythonBase = state->storeFS->resolveSymlinks(CanonPath(pathStr) / "lib");
            if (state->storeFS->maybeLstat(pythonBase)) {
                // Look for python3.* directories
                auto entries = state->storeFS->readDirectory(pythonBase);
                for (auto & [name, type] : entries) {
                    if (name.starts_with("python3.")) {
                        auto sitePackages = pythonBase / name / "site-packages";
                        if (state->storeFS->maybeLstat(sitePackages))
                            pythonPathAdditions.push_back(sitePackages.abs());
                    }
                }
            }

            // Check for Perl modules
            auto perlDir = state->storeFS->resolveSymlinks(CanonPath(pathStr) / "lib" / "perl5");
            if (state->storeFS->maybeLstat(perlDir))
                perlLibAdditions.push_back(perlDir.abs());

            // Check for share directory (XDG_DATA_DIRS)
            auto shareDir = state->storeFS->resolveSymlinks(CanonPath(pathStr) / "share");
            if (state->storeFS->maybeLstat(shareDir))
                dataPathAdditions.push_back(shareDir.abs());

            // Process propagated dependencies
            auto propPath = state->storeFS->resolveSymlinks(
                CanonPath(pathStr) / "nix-support" / "propagated-user-env-packages");
            if (auto st = state->storeFS->maybeLstat(propPath); st && st->type == SourceAccessor::tRegular) {
                for (auto & p : tokenizeString<Paths>(state->storeFS->readFile(propPath)))
                    todo.push(store->parseStorePath(p));
            }
        }

        logger->stop();

        if (json) {
            // Output as JSON
            nlohmann::json result = nlohmann::json::object();
            
            if (!pathAdditions.empty())
                result["PATH"] = concatStringsSep(":", pathAdditions);
            
            if (!libPathAdditions.empty()) {
                #ifdef __APPLE__
                result["DYLD_LIBRARY_PATH"] = concatStringsSep(":", libPathAdditions);
                #else
                result["LD_LIBRARY_PATH"] = concatStringsSep(":", libPathAdditions);
                #endif
            }
            
            if (!pkgConfigPathAdditions.empty())
                result["PKG_CONFIG_PATH"] = concatStringsSep(":", pkgConfigPathAdditions);
            
            if (!pythonPathAdditions.empty())
                result["PYTHONPATH"] = concatStringsSep(":", pythonPathAdditions);
            
            if (!perlLibAdditions.empty())
                result["PERL5LIB"] = concatStringsSep(":", perlLibAdditions);
            
            if (!dataPathAdditions.empty())
                result["XDG_DATA_DIRS"] = concatStringsSep(":", dataPathAdditions);

            logger->writeToStdout(result.dump(2) + "\n");
        } else {
            // Output as shell script
            std::ostringstream out;
            
            if (!pathAdditions.empty()) {
                out << "export PATH=\"" << concatStringsSep(":", pathAdditions) << ":$PATH\"\n";
            }
            
            if (!libPathAdditions.empty()) {
                #ifdef __APPLE__
                out << "export DYLD_LIBRARY_PATH=\"" << concatStringsSep(":", libPathAdditions) 
                    << "${DYLD_LIBRARY_PATH:+:$DYLD_LIBRARY_PATH}\"\n";
                #else
                out << "export LD_LIBRARY_PATH=\"" << concatStringsSep(":", libPathAdditions) 
                    << "${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}\"\n";
                #endif
            }
            
            if (!pkgConfigPathAdditions.empty()) {
                out << "export PKG_CONFIG_PATH=\"" << concatStringsSep(":", pkgConfigPathAdditions) 
                    << "${PKG_CONFIG_PATH:+:$PKG_CONFIG_PATH}\"\n";
            }
            
            if (!pythonPathAdditions.empty()) {
                out << "export PYTHONPATH=\"" << concatStringsSep(":", pythonPathAdditions) 
                    << "${PYTHONPATH:+:$PYTHONPATH}\"\n";
            }
            
            if (!perlLibAdditions.empty()) {
                out << "export PERL5LIB=\"" << concatStringsSep(":", perlLibAdditions) 
                    << "${PERL5LIB:+:$PERL5LIB}\"\n";
            }
            
            if (!dataPathAdditions.empty()) {
                out << "export XDG_DATA_DIRS=\"" << concatStringsSep(":", dataPathAdditions) 
                    << "${XDG_DATA_DIRS:+:$XDG_DATA_DIRS}\"\n";
            }

            logger->writeToStdout(out.str());
        }
    }
};

static auto rCmdPrintRuntimeEnv = registerCommand<CmdPrintRuntimeEnv>("print-runtime-env");
