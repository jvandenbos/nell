# Releasing

Nell uses [Semantic Versioning](https://semver.org/). Since 1.0.0
(2026-11-30) the command line (commands, flags, `--json` output) and the
[file formats](file-formats.md) are stable: a minor release may only add to
them, and a change that breaks either needs 2.0. A change to a file format
also bumps that file's own `version` field.

The version is written in three places, and `bin/check-version` (run by
`bin/test`) fails if they don't match:

- `VERSION` in `nell.pro`, compiled in as `NELL_VERSION` and printed by `nell --version`
- `pkgver` in `pkgbuild/PKGBUILD`
- the newest `## [x.y.z]` heading in `CHANGELOG.md`

## Steps

1. Under `## [Unreleased]` in `CHANGELOG.md`, sort the entries into Added,
   Changed, Fixed, and Removed, then rename the heading to
   `## [x.y.z] - YYYY-MM-DD` and add an empty `## [Unreleased]` above it.
   Update the compare links at the bottom.
2. Set `VERSION` in `nell.pro` and `pkgver` in `pkgbuild/PKGBUILD`; reset `pkgrel=1`.
   Point the `git clone --branch` line in `README.md` § Install at the new tag.
3. `bin/test`: the version check and the suite must both pass.
4. `bin/install`, then `nell --version` to confirm the installed binary.
5. Commit as `Release x.y.z`, run `git tag -a vx.y.z -m "Nell x.y.z"`, and
   `git push --follow-tags`.
6. Publish the GitHub Release from the tag, with the changelog section as
   its notes, so the releases page is not a list of bare tags:

   ```sh
   awk '/^## \[x\.y\.z\]/{f=1;next} /^## \[/{f=0} f' CHANGELOG.md > /tmp/nell-notes.md
   gh release create vx.y.z --verify-tag --latest --title "Nell x.y.z" --notes-file /tmp/nell-notes.md
   ```

   Then attach a package built from the tag, not the checkout: build the
   published recipe (`pkgbuilds/nell/` in the omarchy-pkgs fork, bumped to
   the new tag and checksum) in `archlinux:base-devel` as shown under
   "The Omarchy package", `gh release upload vx.y.z nell-x.y.z-1-x86_64.pkg.tar.zst`,
   and put the `pacman -U` line and the package's SHA-256 at the top of the
   notes. Download it back with curl and compare the checksum. The README's
   `pacman -U` line names the version too.

   `--verify-tag` refuses if the tag has not been pushed; `--latest` keeps
   the newest version pinned at the top. 0.1.0 to 0.3.0 were created this
   way after the fact on 2026-10-26.

## The PKGBUILD is a local recipe

`pkgbuild/PKGBUILD` builds and packages the checkout it sits in: `source=()`
and `sha256sums=()` are empty and `build()` runs `bin/build` in `$startdir/..`.
That suits `bin/install` on this machine, but the package it makes is only
whatever the working tree held, and the version check can't prove otherwise.
A package published for others (the AUR, a repository) would need a
`source` pinned to the release, such as the `vX.Y.Z` tag's tarball from
GitHub, with its `sha256sums`; a `build()` in `$srcdir` from that source in a
clean directory, not the checkout; and a `check()` running the suite, which
covers `nell --version`, the commands, and the window starting.

## The Omarchy package

The published recipe is `pkgbuilds/nell/` in
[omacom/omarchy-pkgs](https://github.com/omacom/omarchy-pkgs) (submitted as
PR #1674 on 2026-10-26). It builds from the `vX.Y.Z` tag's tarball and runs
`bin/test` as `check()`, and its upstream watch follows this repository's
tags, so a pushed release tag is picked up by their bot without another PR.
It deliberately omits the local recipe's `conflicts`/`replaces` on `quire`:
that name belongs to an unrelated AUR package.

The bot only moves `pkgver` and the checksum. A release that changes what
Nell depends on needs the published recipe's `depends` edited by hand, as
0.5.0 did for `zlib`.

Until it merges, the PR waits for a maintainer's `build-approved` label
(still unlabelled on 2026-11-17, when the branch was merged up to `master`
and a comment asked for it). Their `release/owners.json` needs a line per
package, written by `bin/release-owners nell`, which needs Arch's `makepkg`.
On a machine that isn't Arch, run it in the container their CI uses, from the
fork's checkout (`~/code/omarchy-pkgs`); the tool drops to `nobody`, so work
on a copy and take the file back out:

```sh
docker run --rm -v "$PWD:/src:ro" -v "$OUT:/out" ghcr.io/archlinux/archlinux:base-devel bash -lc '
  pacman -Syu --noconfirm git jq python python-yaml libarchive
  cp -a /src /w && chown -R nobody:nobody /w && cd /w
  bin/release-owners nell && bin/release-owners --check
  cp release/owners.json /out/'
```
