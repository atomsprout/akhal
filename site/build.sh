#!/bin/sh
# Builds the site into site/out. Its pages are the repository's own Markdown, copied into site/src
# first: Blood's package manager refuses symbolic links in a package's Git tree.
set -eu
cd "$(dirname "$0")/.."
mkdir -p site/src/docs site/src/httparena
cp README.md LICENSE site/src/
cp docs/ROADMAP.md site/src/docs/
cp httparena/README.md site/src/httparena/
mdbook build site
# The guide is a part of the site, not all of it: the first page is site/home.
cp site/home/index.html site/home/styles.css site/home/favicon.svg site/out/
