# Building fyai

This document tells you how to build `fyai` from source. It lists the CMake
options and the build targets. For the rules of the test suite, see
`CLAUDE.md`. For how to use the program, see the [user guide](user-guide.md).

## Quick start

```sh
cmake -S . -B build -G Ninja
cmake --build build -j "$(nproc)"
export PATH="$PWD/build:$PATH"
fyai --help
```

`-G Ninja` is optional. If you give no `CMAKE_BUILD_TYPE`, CMake uses
`Release`.

## Requirements

| Item                   | Requirement                                        |
| ---------------------- | -------------------------------------------------- |
| C compiler             | GCC or Clang. GNU C2x is used; GNU C11 is the fallback. |
| CMake                  | 3.14 or newer                                      |
| git                    | Gives the version string. Fetches libraries.       |
| OpenSSL, zlib          | Development packages                               |
| pkg-config             | Static builds and `ENABLE_LIBSECRET` only          |
| Python 3, `yq`, `zstd` | Code generators of the fetched libfyts library     |
| libcurl                | Optional. Without it, CMake builds a small libcurl. |

Supported platforms: Linux and macOS (Apple silicon). Platform code is in
separate backends. See [source-layout.md](source-layout.md).

Ubuntu or Debian:

```sh
sudo apt-get install build-essential cmake ninja-build git pkg-config \
	libssl-dev zlib1g-dev libcurl4-openssl-dev python3 yq zstd
```

macOS:

```sh
brew install cmake ninja curl openssl zstd
python3 -m pip install yq
```

The version string comes from `scripts/git-version-gen`. It reads the git
history or a `.tarball-version` file. If both are missing, CMake prints a
warning and uses `0.0.0`.

## Dependencies

For each dependency, CMake tries these steps in order:

1. A target that a parent project already defines.
2. An installed package.
3. A fetch of a pinned git revision (`FetchContent`).

A machine with a C toolchain, OpenSSL and zlib therefore needs nothing else.

| Library       | Use                                  | If not installed                |
| ------------- | ------------------------------------ | ------------------------------- |
| libfyaml 1.0  | Data model, YAML, JSON, arenas       | Fetched                         |
| libfypalette  | Terminal colours and capability probe | Fetched                        |
| libfymd4c     | Markdown renderer and themes         | Fetched                         |
| libfymermaid  | Diagram rendering                    | Fetched                         |
| libfytimui    | Terminal UI                          | Fetched                         |
| libfyvterm    | Terminal emulator                    | Fetched                         |
| libcurl       | HTTP client                          | Built from source (curl 8.22)   |
| QuickJS `libregexp` | Regular expressions of JSON Schema (MIT) | In the source tree |
| OpenSSL, zlib | TLS and compression                  | You must install them           |

The pinned revisions are in `CMakeLists.txt`. To move every pin to the tip of
its upstream `master` branch, run `scripts/update-pins.py`. It edits the files
that hold a pin and does not commit.

### Use your own libfyaml

To build against a libfyaml that you changed, name its build directory:

```sh
cmake -S . -B build -DWITH_LIBFYAML=$HOME/src/libfyaml/build
```

CMake then requires libfyaml 1.0 or newer from that directory and searches
nowhere else.

## CMake options

Set an option with `-DNAME=VALUE` when you configure.

### Build type and checks

| Option               | Default             | Meaning                                  |
| -------------------- | ------------------- | ---------------------------------------- |
| `CMAKE_BUILD_TYPE`   | `Release`           | `Release`, `Debug`, `RelWithDebInfo` or `MinSizeRel` |
| `ENABLE_ASAN`        | `OFF`               | Build with the address and undefined-behavior sanitizers |
| `BUILD_TESTING`      | `ON`                | Build `fyai_test` and register the tests |
| `FYAI_TIMEOUT_SCALE` | `1` (`3` with ASAN) | Multiplier for every test deadline. Use an integer of 1 or more. |

Use ASAN for changes to the parser, storage, tools, events and YAML. A
sanitizer needs a dynamic libc, so a fully static glibc build cannot use it.

### Linking

Select at most one static mode. If you select `FYAI_STATIC` and
`FYAI_MOSTLY_STATIC` together, configure fails.

| Option               | Default | Meaning                                       |
| -------------------- | ------- | --------------------------------------------- |
| `FYAI_MOSTLY_STATIC` | `OFF`   | Static dependencies. libc, libm and the loader stay dynamic. This is the portable glibc build. |
| `FYAI_STATIC`        | `OFF`   | Fully static link with the host libc. Legacy. Not portable: glibc name lookup needs the host libraries. |
| `FYAI_MUSL_STATIC`   | `OFF`   | Fully static link with a musl toolchain. It also sets `FYAI_STATIC`. |

A static build needs static archives of libfyaml (`libfyaml.a`, found through
pkg-config) and zlib (`libz.a`). Configure stops with a message if one is
missing. CMake never fetches libfyaml for a static build. It still fetches
and builds the other libraries and curl as static archives.

The scripts in [Static builds](#static-builds) set all of this up for you.

### Features

| Option             | Default | Meaning                                         |
| ------------------ | ------- | ----------------------------------------------- |
| `ENABLE_LIBSECRET` | `OFF`   | Store credentials in the Linux Secret Service. Needs `libsecret-1`. Cannot be used with a static build. |
| `FYAI_WEB`         | `OFF`   | Build the web page and install it with a `fyai-web` launcher. Needs node 20 or newer. |
| `FYAI_DESKTOP`     | `OFF`   | Package the Electron desktop app. Needs `FYAI_WEB`. Works on Linux and macOS. It is about 350 MB and downloads Electron. Only Linux installs the app with `cmake --install`. On macOS, the app is the bundle `fyai.app` (see [Release app bundles](#release-app-bundles)). |

If node is older than 20, CMake leaves the page out of the build and prints a
message. It is not an error.

### Dependency and tooling options

| Option                     | Default                | Meaning                          |
| -------------------------- | ---------------------- | -------------------------------- |
| `WITH_LIBFYAML`            | empty                  | Build directory of your libfyaml |
| `FYAI_REGEX_ENGINE`        | `libregexp`            | `pcre2` uses the installed PCRE2 (`libpcre2-dev`) for schema patterns |
| `FYAI_WITH_LIBFYAML_TAGS`  | `ON`                   | Add the fetched libfyaml sources to the `ctags` output |
| `FYAI_SCRIPT_JOBS`         | `12`                   | Parallel jobs of the script builds (`static-*`, `filc*`) |
| `FYAI_CHECK_TIMEOUT_SCALE` | `3`                    | Wait multiplier for the `check-*` targets |
| `FYAI_FILC_DIR`            | `$FILC`, else `~/filc` | Fil-C distribution               |

Standard CMake variables also work: `CMAKE_C_COMPILER`,
`CMAKE_INSTALL_PREFIX`, `CMAKE_TOOLCHAIN_FILE` and `CMAKE_PREFIX_PATH`.
CMake always writes `compile_commands.json` to the build directory, so
`clangd` works with no setup.

### Cross compiling

In a cross build, the build host cannot run the image tool. CMake then embeds
empty images of the command definitions and the catalogue, and omits the
seccomp filter for UDP. The program works, but it starts more slowly because
it parses the text.

## Build targets

Run a target with `cmake --build build --target NAME`.

| Target                       | Job                                          |
| ---------------------------- | -------------------------------------------- |
| `all` (default)              | Build `fyai` and, with `BUILD_TESTING`, `fyai_test` |
| `parallel-test`              | Build, then run the full suite on all cores  |
| `docs-commands`              | Write `doc/commands.md` from `data/commands.yaml` |
| `pmccabe`                    | Show the five most complex functions (needs `pmccabe`) |
| `ctags`                      | Write tag files (needs `ctags`)              |
| `acp-testsuite`              | Run the external ACP compatibility kit. It downloads a pinned kit. |
| `claude-agent-sdk-testsuite` | Run the Claude Agent SDK suite against fyai. It calls a real model and costs money. |
| `static-native`              | Build a mostly-static executable with a script: `out/static-native/fyai` |
| `static-native-debug`        | The same, with `RelWithDebInfo`              |
| `static-asan`                | Build a static-library executable with ASAN and UBSAN |
| `check-static-asan`          | Build `static-asan`, then run the functional cases against it |
| `filc`, `filc-debug`         | Fil-C build. Defined only if a Fil-C toolchain exists. |
| `check-filc`                 | Build `filc`, then run the functional cases against it |
| `fyai-web*`, `fyai-desktop*` | Web page and desktop app. See [below](#web-page-and-desktop-app). |

After you change `data/commands.yaml`, run the `docs-commands` target. The
case `commands_reference` fails when `doc/commands.md` is out of date.

## Install

```sh
cmake --install build --prefix /usr/local
```

This installs:

- `fyai` and `git-remote-fyai` to `bin/`.
- `README.md` and `config.yaml.sample` to `share/doc/fyai/`.
- `fyai_source.py`, the Python client for event generators, to
  `share/fyai/python/`.

The installed binary has the rpath `$ORIGIN/../lib` (`@loader_path/../lib`
on macOS). It finds shared libraries that you install beside it.

## Testing

```sh
ninja -C build parallel-test                # full suite
./build/fyai_test --list                    # list the unit tests
./build/fyai_test oauth/plain_redirect      # run one unit test
ctest --test-dir build -R fyai/unit/oauth   # select tests by regular expression
```

- Always give a job count: `-j "$(nproc)"` for `cmake --build` and `ctest`.
- Test names are `fyai/unit/...` and `fyai/case_NAME`.
- A case is a script in `tests/cases/`. It runs the real binary against the
  mock provider (`fyai __mock-server`) with a private `HOME` and `XDG_*`, on
  localhost only. Cases need Python 3.
- A case that exits with code 77 is skipped.
- Cases that use a PTY take the lock `fyai_pty`. They run one at a time,
  whatever the job count is.
- Cases with the prefix `vg_` or `nightly_` have the label `nightly`. Skip them with
  `ctest -LE nightly`.
- `FYAI_TIMEOUT_SCALE` multiplies every deadline. Set it when you configure,
  or export it to change one run. Use it for slow hosts. It never changes
  pacing.
- Before you push a change to a PTY case or to timing, run
  `ctest --test-dir build -j96 --repeat until-fail:5`. If it fails, fix the
  order of the steps. Do not raise a deadline.

### Run the suite with ASAN

Do this after a change to the parser, storage, tools, events or YAML:

```sh
cmake -S . -B build-asan -G Ninja -DENABLE_ASAN=ON -DCMAKE_BUILD_TYPE=Debug
cmake --build build-asan -j "$(nproc)"
ctest --test-dir build-asan -j "$(nproc)" --output-on-failure
```

### Run the cases against another executable

Set `FYAI_TEST_BIN` to the executable. The cases read it in place of
`FYAI_BIN`. The unit tests link the sources, so they do not use it.

### Sandbox cases on Ubuntu

Ubuntu 24.04 and newer restrict unprivileged user namespaces with AppArmor.
The sandbox cases need them. Install the profile that fyai prints:

```sh
sudo apt-get install bubblewrap apparmor-profiles
build/fyai sandbox apparmor | sudo tee /etc/apparmor.d/fyai >/dev/null
sudo apparmor_parser -r /etc/apparmor.d/fyai
```

See [apparmor-userns.md](apparmor-userns.md). Without the profile, the cases
that need user namespaces skip.

## Static builds

A static build gives one executable that does not need the libraries of the
build host.

### Mostly static, on this machine

Use the CMake option:

```sh
cmake -S . -B build-static -DFYAI_MOSTLY_STATIC=ON
cmake --build build-static -j "$(nproc)"
```

Or use the script, which does not need an installed libfyaml:

```sh
scripts/build-static-native.sh [-b BUILD_DIR] [-j JOBS] [-t TYPE] [-o OUTPUT]
```

The script builds a static libfyaml in a private prefix. It hides the libfy*
packages that are installed, so the result does not depend on them. It
installs nothing outside the build directory. The targets `static-native`
and `static-native-debug` run this script.

### In Docker

A clean Ubuntu 24.04 image builds the executable. The script copies it out:

```sh
scripts/build-static-docker.sh -m mostly out/fyai
scripts/build-static-docker.sh -m musl out/fyai-musl
```

`-m` selects `mostly`, `musl` or `full`. The musl mode first builds musl,
zlib and OpenSSL under `/opt/musl`. To call Docker yourself:

```sh
docker build -f docker/Dockerfile.static --build-arg STATIC_MODE=musl \
	--build-arg BUILD_JOBS=4 -t fyai-musl-static .
```

`BUILD_JOBS` (default 2) limits the compile jobs. A large source file needs
much memory, and a small Docker VM kills the compiler if every core runs it.

### With sanitizers

A fully static ASAN executable is not possible. The compiler rejects
`-static` with `-fsanitize=address`. Use the target `static-asan` instead. It
builds zlib, OpenSSL, libfyaml, the other libraries and libcurl from source
with the sanitizers. It keeps the C library dynamic and links the sanitizer
runtime in. The target `check-static-asan` runs the functional cases against
the result.

### Test the fetch path

To check that a dynamic build works on a clean system:

```sh
docker build -f docker/Dockerfile.fetch -t fyai-fetch .
docker run --rm fyai-fetch fyai --help
docker build -f docker/Dockerfile.fetch \
	--build-arg BUILD_TYPE=Debug --build-arg ENABLE_ASAN=ON -t fyai-asan .
```

## Fil-C build

fyai builds and runs with [Fil-C](https://fil-c.org/), a memory-safe C
implementation.

**You need a patched Fil-C.** Upstream Fil-C does not yet have the features
that fyai needs. The patches are in the open upstream pull request
[pizlonator/fil-c#360](https://github.com/pizlonator/fil-c/pull/360)
(branch `deluge` of `pantoniou/fil-c`). Build your toolchain from that branch
until the pull request is merged. They add:

- `zgc_reserve_at(address, length)`: maps memory at an exact address. fyai
  needs it to place the durable arenas at their configured base address.
- `zcall_on_fresh_stack()`: lets a program map a range again at the same
  address.
- Support for namespaces and capabilities: `unshare`, `setns`, `syncfs`,
  capability calls, Landlock network rules, and `syscall(SYS_clone)`. The
  sandbox needs them.
- Better garbage collector behavior for large mappings.

A toolchain without these patches fails to build or to run fyai. To check
your toolchain, look for the macro `FILC_HAS_ZGC_RESERVE_AT`.

If `$FILC` or `~/filc` holds a patched toolchain, CMake defines the targets
`filc`, `filc-debug` and `check-filc`:

```sh
cmake -S . -B build -G Ninja
cmake --build build --target filc
cmake --build build --target check-filc
```

Or call the script:

```sh
FILC=~/filc scripts/build-filc.sh -b build-filc -o out/filc
```

Run the result with `LD_LIBRARY_PATH=$FILC/pizfix/lib`. The build omits the
crash handler and the kernel keyring secret store. `check-filc` skips the
cases that do not apply. See [filc.md](filc.md).

## Web page and desktop app

Nothing here builds unless you run one of these targets or set
`FYAI_WEB=ON`. The reason: npm installs a large dependency tree, and a change
to the C code never needs it. All work happens in `<build>/web`. The source
tree is not written.

| Target                 | Job                                              |
| ---------------------- | ------------------------------------------------ |
| `fyai-web-install`     | Run `npm ci` if `node_modules` is missing or old |
| `fyai-web`             | Build the page into `web/dist`                   |
| `fyai-web-dev`         | Run the bridge and Vite for editing              |
| `fyai-web-test`        | Run the unit tests of the page                   |
| `fyai-web-turn`        | Run the bridge and the mock provider for one turn |
| `fyai-web-e2e`         | Test the page in a browser. Needs a provider key. Never part of CTest. |
| `fyai-desktop`         | Open the desktop window from the built page      |
| `fyai-desktop-package` | Package the app into `dist-app/fyai-<os>-<arch>/`. `<os>` is `linux` or `darwin`. |

### Release app bundles

The workflow `.github/workflows/web-release.yaml` ("Web release (desktop app)")
builds the desktop app for each release. It runs after "Release
(mostly-static)" publishes a tag. A manual run names the tag.

For each platform, the workflow:

1. Downloads the `fyai` tarball of that release.
2. Builds the page (`npm ci`, `npm run build`).
3. Bundles that `fyai` with `web/scripts/bundle-fyai.sh`, so the app carries
   the same `fyai` as the tarballs.
4. Packages the app with `web/scripts/package.sh --skip-build`.
5. Attaches the archive to the release.

| Platform      | Output of `package.sh`                  | Release asset                |
| ------------- | --------------------------------------- | ---------------------------- |
| Linux x86_64  | `dist-app/fyai-linux-x64/`              | `fyai-app-linux-x86_64.tar.gz` |
| macOS arm64   | `dist-app/fyai-darwin-arm64/fyai.app`   | `fyai-app-macos-arm64.zip`   |

The macOS bundle is made with `ditto -c -k --sequesterRsrc --keepParent`.

`package.sh` signs the macOS app ad hoc, so that its signature verifies. The
app is not signed with a Developer ID and is not notarized, so a user must
remove the quarantine mark before it opens. See [macos.md](macos.md). Signing
and notarization need the repository secrets `APPLE_CERTIFICATE`,
`APPLE_CERTIFICATE_PASSWORD`, `APPLE_ID`, `APPLE_TEAM_ID` and
`APPLE_APP_PASSWORD`.

To make the same bundle on your machine, build the page and run
`scripts/package.sh` from the directory `<build>/web` (`--bundle-fyai` adds a
`fyai`), or use the target `fyai-desktop-package`.

The page tools need node 20 and `rsync`. The bridge runs on node 18. With
`FYAI_WEB=ON`, the unit tests of the page are registered with CTest.

## Troubleshooting

The end of the configure output lists the version, the compiler, the build
type, and the values of `HAVE_ASAN`, `FYAI_MOSTLY_STATIC`, `FYAI_STATIC`,
`FYAI_MUSL_STATIC`, `ENABLE_LIBSECRET` and `FYAI_WEB`. Read it first.

| Message or symptom | Cause and fix |
| ------------------ | ------------- |
| `static builds require a static ... archive` | `libz.a` or `libfyaml.a` is missing. Install it, or use `scripts/build-static-native.sh`. |
| `Pick only one of FYAI_STATIC or FYAI_MOSTLY_STATIC` | Clear one of the two options. |
| `cannot derive the version` | The tree has no git history and no `.tarball-version`. Build from a clone, or add the file. |
| A fetch fails | Each fetched library needs network access to GitHub. Install the libfy* packages, or use `-DFETCHCONTENT_SOURCE_DIR_<NAME>=PATH` for a local checkout. |
| The compiler is killed | The machine is out of memory. Lower the job count. |
| A source line expands to more than a megabyte | A macro nests too deeply. See the macro rule in `CLAUDE.md`. Check with `-E`. |
| Old results after an option change | CMake caches the dependency targets. Delete the build directory when you change a static mode, `WITH_LIBFYAML` or `ENABLE_ASAN`. |

## Continuous integration

`.github/workflows/cmake.yaml` builds with Ninja on Ubuntu and macOS. It
builds `Release`, and `Debug` with `ENABLE_ASAN=ON`, and then runs the full
suite. It sets `FYAI_TIMEOUT_SCALE` to 3 (6 with ASAN) because the hosted
runners are slow. Push builds skip the `nightly` cases. The nightly schedule
runs the whole suite. `.github/workflows/release.yaml` builds the
mostly-static release executables.
