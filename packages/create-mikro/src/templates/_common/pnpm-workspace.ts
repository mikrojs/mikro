/** For apps: pnpm stops an install over install scripts nobody has decided
 *  on, and this skips them all without naming packages. It also skips the
 *  project's own `prepack`, which a board package needs. */
export const pnpmWorkspace = `\
# No dependency of this project needs its install script, and pnpm stops an
# install over scripts it has no decision for. Remove this line if you add a
# dependency that needs one, or install scripts of your own.
ignoreScripts: true
`

/** For an app made by a pre-release: previews are often hours old, and pnpm
 *  resolves a tag whose version is too new to an older preview of another PR. */
export const pnpmWorkspacePreview = `
# This project uses a Mikro.js preview. pnpm skips versions younger than
# minimumReleaseAge, and for a tag such as mikro@pr-123 it installs an older
# preview instead. Remove these lines once you use a release.
minimumReleaseAgeExclude:
  - mikro
  - '@mikrojs/*'
`
