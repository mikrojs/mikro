`mikro` now works on its own inside a project, without `npx` or `pn` before it. Install the shell command once from any project (`mikro` shows a tip about it until it is installed or `mikro shell dismiss` turns the tip off):

```sh
npx mikro shell install
```

It writes `~/.local/bin/mikro`, a small script that runs the current project's `mikro`. Outside a project it runs the commands that need no project, such as `mikro ls` and `mikro flash`, through `npx`. It also prints one line for the shell's startup file, which puts `~/.local/bin` on the `PATH` and turns on completion. A completion file installed by hand with `mikro completion <shell>` is no longer needed and can be deleted.

A globally installed `mikro` now runs the project's own `mikro` when used inside a project, so an old global install no longer fails in projects that need a newer version. Outside a project it runs as before.
