// Branch the rolling release PR is created from. Used as the gate for
// triggering the `release` mode in release.yml on PR merge.
export const RELEASE_BRANCH = 'ci/release-main'

// Label that opts a PR into a one-shot preview publish. The label is
// removed by the release workflow after a successful publish, so each
// preview must be explicitly opted in via re-adding the label.
export const PREVIEW_LABEL = 'release:preview'

// Where `publish` puts a release until `promote` moves <tag>. One per tag, as
// channels can release at the same time.
export function holdingTagFor(tag: string): string {
  if (tag.startsWith('pending')) throw new Error(`Not a tag to promote to: ${tag}`)
  return `pending-${tag}`
}
