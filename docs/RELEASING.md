# Releasing

Only the owner publishes a release or changes the repository's visibility.

## Prepare

1. Change the version in the three places that hold it. `tests/package_test`
   fails if they differ.
   - `Version` in `src/cli.h`
   - `pkgver` in `pkgbuild/PKGBUILD`
   - `pkgver` in `pkgbuild/aur/PKGBUILD`; also reset `pkgrel` to 1 in both
     recipes, and the AUR checksum to 64 zeros.
2. In `CHANGELOG.md`, replace "unreleased" with the date and review the known
   issues. Check the device table in the README.
3. Run `bin/build` and `bin/test`, then merge the pull request.

## Tag and publish

From an up-to-date `main` with a clean tree:

```sh
version=0.1.0
bin/build && bin/test
test "$(build/omaneon --version)" = "$version"
git tag -a "v$version" -m "Omaneon $version"
git push origin "v$version"
awk -v v="$version" '/^## /{on = ($2 == v); next} on' CHANGELOG.md > /tmp/omaneon-notes.md
gh release create "v$version" --verify-tag --title "Omaneon $version" --notes-file /tmp/omaneon-notes.md
```

Never move a published tag. Packages pin the checksum of its tarball, so a
correction needs a new version.

## Check the tarball

Download it without credentials and record its checksum in
`pkgbuild/aur/PKGBUILD`. The tag cannot contain its own checksum, so this goes
in a later commit.

```sh
curl -fL -o "/tmp/omaneon-$version.tar.gz" \
  "https://github.com/ivand890/omaneon/archive/refs/tags/v$version.tar.gz"
sha256sum "/tmp/omaneon-$version.tar.gz"
```

Then run `makepkg` in a copy of `pkgbuild/aur/`. It builds the tarball and runs
the test suite.
