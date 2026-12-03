# Getting started

This chapter installs PaykanLang, runs a first program and builds it into an executable.

## What you need

`paykan run` compiles a program and runs it in process, with no C compiler involved, but
`paykan build` links the executable it writes with the **C compiler of your system**: `cc`,
or the compiler named by the `CC` environment variable. So whichever way you install
PaykanLang, make sure a C compiler is installed:

- on Debian or Ubuntu, `sudo apt install build-essential` (or just `gcc`);
- on macOS, `xcode-select --install` (the Command Line Tools provide `cc`).

## Installing

### From a release tarball

Every [GitHub release](https://github.com/parsabee/PaykanLang/releases) carries a tarball
per platform, `paykanlang-<version>-linux-x86_64.tar.gz`,
`paykanlang-<version>-linux-arm64.tar.gz` and `paykanlang-<version>-macos-arm64.tar.gz`, each
with a `.sha256` file next to it. A tarball
unpacks into a `paykanlang/` directory holding the `paykan` compiler in `bin/` and the
runtime that compiled programs link against in `lib/` and `include/`. Unpack it anywhere
and put its `bin/` on your `PATH`:

```sh
$ sha256sum -c paykanlang-<version>-linux-x86_64.tar.gz.sha256   # macOS: shasum -a 256 -c
$ tar -xzf paykanlang-<version>-linux-x86_64.tar.gz
$ export PATH="$PWD/paykanlang/bin:$PATH"
$ paykan --version
```

`paykan` finds its runtime relative to its own location, so keep the directory together.

### With apt (Debian and Ubuntu)

On Debian, Ubuntu and their derivatives (x86_64 or ARM64), download the `.deb` for your
architecture (`amd64` or `arm64`) from the
[latest release](https://github.com/parsabee/PaykanLang/releases/latest) and install it with
`apt`:

```sh
$ curl -fLO https://github.com/parsabee/PaykanLang/releases/download/v<version>/paykanlang_<version>_amd64.deb
$ sudo apt install ./paykanlang_<version>_amd64.deb
```

Or add PaykanLang's apt repository once, signed with its own key, and install and upgrade
`paykanlang` like any other package:

```sh
$ sudo curl -fsSLo /usr/share/keyrings/paykanlang.gpg https://parsabee.github.io/paykanlang-apt/paykanlang.gpg
$ echo "deb [signed-by=/usr/share/keyrings/paykanlang.gpg] https://parsabee.github.io/paykanlang-apt stable main" |
  sudo tee /etc/apt/sources.list.d/paykanlang.list
$ sudo apt update
$ sudo apt install paykanlang
```

The repository keeps the latest few releases; older `.deb` files stay on their release pages.

### With Homebrew (macOS and Linux)

The formula is in the tap
[`parsabee/homebrew-paykanlang`](https://github.com/parsabee/homebrew-paykanlang), which
`brew install` taps by itself:

```sh
$ brew install parsabee/paykanlang/paykanlang
$ paykan --version
```

If you tapped the compiler's repository for an earlier release, point the tap at the new
repository once: `brew tap --custom-remote parsabee/paykanlang https://github.com/parsabee/homebrew-paykanlang`.

The release tarballs, the Debian package and the Homebrew formula (which installs the
release tarballs) hold the same compiler: the default frontend and the `mlir` backend,
with LLVM linked in statically, so nothing else needs installing.

### From source

Building PaykanLang needs CMake 3.24 or newer, a C++20 compiler and LLVM 22.1.8 with MLIR,
which the configure step downloads (and, as always, a C compiler to link executables with):

```sh
$ git clone https://github.com/parsabee/PaykanLang.git
$ cd PaykanLang
$ cmake -B build
$ cmake --build build --parallel
$ build/bin/paykan --version
```

The first configure downloads LLVM's prebuilt release, MLIR included, once into
`build/third-party/llvm`; `-DLLVM_DIR=<llvm>/lib/cmake/llvm` uses an LLVM 22.1.8 you
already have instead. The prebuilt LLVM links with zlib and zstd from the system (`sudo apt
install zlib1g-dev libzstd-dev` on Debian and Ubuntu, `brew install zstd` on macOS). The
default build downloads nothing else. It does not build the tests; configure with
`-DPAYKAN_BUILD_ALL_TESTS=ON` to build them all, or name the suites you want with
`-DPAYKAN_BUILD_TESTS=<suites>` (the README's [Testing](../../README.md#testing) section
lists them). To install the compiler, its runtime and the standard library under a prefix:

```sh
$ cmake --install build --prefix /usr/local
```

[The `paykan` command](17-the-paykan-command.md#backends) describes the backend.

### Checking the installation

`paykan --version` prints the version and lists the frontend and backends the compiler
has, with the standard library it uses and the plugin directories it searches:

```text
$ paykan --version
PaykanLang <version>
accepts plugins built with PaykanLang <version>
frontend recursive-descent (built with PaykanLang <version>, compatible)
backend mlir (built with PaykanLang <version>, compatible): MLIR <llvm-version>
plugin API <version>
standard library: <prefix>/lib/paykan/stdlib/<version>
plugin directories: ...
```

## Hello, world

Create a file called `hello.pkn`:

```pkn
import ::io;

fn main() -> int {
  io::println("Hello, world!");
  return 0;
}
```

Output:

```
Hello, world!
```

and run it:

```sh
$ paykan hello.pkn
Hello, world!
```

A few things to notice:

- Every program has a function called `main`, where execution starts. `main` returns an
  `int`, which becomes the program's **exit status**: return `0` for success.
- `fn` declares a function; its return type comes after `->`.
- Statements end with a semicolon, and blocks use braces.
- `import ::io;` brings in the standard library's input/output module, and `io::println`
  prints one value followed by a newline. (`io::print` leaves out the newline.) Printing is
  not built into the language: a program that prints imports `::io`.
- Comments start with `//` and run to the end of the line. There are no block comments.

## Running and building

`paykan hello.pkn` is short for `paykan run hello.pkn`: it compiles the program and runs it
right away. Anything after the file name is passed to the program as its command-line
arguments ([Command-line arguments](../stdlib/io.md#command-line-arguments) shows how to
read them):

```sh
$ paykan run hello.pkn
Hello, world!
```

`paykan build` compiles the program into a standalone native executable instead. `-o`
names it; without `-o`, the executable is named after the source file, without the `.pkn`:

```sh
$ paykan build hello.pkn -o hello
$ ./hello
Hello, world!
$ echo $?
0
```

The executable has the PaykanLang runtime linked in, so it runs without `paykan` or the
`.pkn` source.

After the first run you will find a `.paykan_cache/` directory next to `hello.pkn`. It holds
the imported modules in compiled form, so that the next run only recompiles what changed.
It is safe to delete at any time; [The compilation
cache](17-the-paykan-command.md#the-compilation-cache) says more.

## When something is wrong

PaykanLang checks the whole program before it runs any of it. A type error stops
compilation with a message that points at the problem:

```pkn
fn main() -> int {
  let count: int = "three";
  return 0;
}
```

Error:

```
main.pkn:2:3: error: initializer of type 'Str' does not match declared type 'int' for variable 'count'
```

The message gives the file, line and column, then shows the offending line with the
expression underlined. `paykan` exits with status 1 when a program does not compile.

Some errors can only be found while the program runs, such as an array index out of bounds
or a division by zero. These **panics** print a message starting with `paykan:` to standard
error and stop the program:

```text
$ paykan crash.pkn
paykan: integer division or modulo by zero
$ echo $?
134
```

Output printed before a panic is never lost: standard output is flushed first.

## Source files

PaykanLang source files use the `.pkn` extension. The main file, the one `paykan` is
given, may have another one (`.pk`, say, which `build` drops from the executable's name as
it drops `.pkn`), but an imported module is found only as a `.pkn` file or a prebuilt
`.pkm` ([Modules](15-modules.md)). A file contains only declarations (imports, functions,
classes, structs, enums, traits and `implement` blocks), in any order: a function may call
another one declared further down the file. There are no statements at the top level, so
all code lives in functions. [Program Structure](02-basics.md#program-structure) gives the
rules.

Next, [Basics](02-basics.md) covers the core of the language.
