`mikro` now works on its own inside a project, without `npx` or `pn` before it. Install the shell helper once, from any project:

```sh
npx mikro shell install
```

The command also prints one line for the shell's startup file, which turns on completion. A completion file installed by hand with `mikro completion <shell>` can be deleted.

A globally installed `mikro` now runs the project's own `mikro` inside a project, so an old global install no longer fails in projects that need a newer version.
