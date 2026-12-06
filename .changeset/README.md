# Changesets

A changeset is an optional release note for a pull request. The PR title still decides the version bump and the changelog entry; a changeset adds text under that entry, such as migration steps for a breaking change.

## Adding one

Add a markdown file to this folder, named after the change with a short random suffix so two PRs can't pick the same name, for example `.changeset/cli-require-esm-7f3a.md`:

````md
Apps now need `"type": "module"` in their package.json. Add it, then rebuild:

```sh
pn mikro build
```
````

Plain markdown only. This is not the changesets tool's format: no `---` frontmatter and no bump, since the PR title decides the bump. Frontmatter would show up in the changelog as text.

Write it for the people who use Mikro.js. The text goes into the changelog and the GitHub release as written, indented under the PR's entry.

The release PR uses the pending changesets and then deletes them.
