The build no longer deploys a whole `static/` folder. It deploys each file the app reads with `readFile` or `readStream` from `mikro/fs`, when the path is a relative string, or `import.meta.dirname` followed by a string. A file read by a path made at runtime, such as `` `${import.meta.dirname}/static/${name}` ``, is no longer on the device. List those files in `build.include`:

```ts
export default defineConfig({
  build: {include: ['app/static/**']},
})
```

The recommended ESLint config warns about these reads with `@mikrojs/no-untraced-file-read`. The build now also fails when a file that the app reads by a known path is missing.

In a bundled app (`build.bundle`), `import.meta.dirname` in a module is now that module's own folder, as it is without bundling. It used to be the entry's folder in every module.
