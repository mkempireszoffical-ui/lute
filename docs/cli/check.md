# check

Type check Luau files.

## Usage

```bash
lute check <file1.luau> [file2.luau...]
```

## Options

### `-j<N>`

Type check with `N` threads. Defaults to the number of hardware threads, up to 8.

### `-h, --help`

Display this usage message.

## Ignored paths

`lute.check.ignores` in `.config.luau` lists gitignore-style globs. `lute check` does not type check paths that match.

```luau
return {
    lute = {
        check = {
            ignores = { "**/*.d.luau", "**/*.snap.luau" },
        },
    },
}
```

`lute check` looks for `.config.luau` in the working directory and its parents, and uses `ignores` from the nearest file that sets it. Globs are relative to that file's directory. A pattern with no `/` matches a file in any directory, and `**` matches across directories, so `**/generated/**` skips files under `generated`. Prefix a pattern with `!` to type check a file that another pattern ignores. Empty lines and lines starting with `#` are skipped.

`ignores` is read from the same `lute.check` table as other check settings. An empty list sets no ignores and does not fall through to a parent config.

These ignores apply to the paths passed on the command line. A module required by a file that is checked is still type checked.
