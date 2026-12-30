#!/bin/sh
# Builds the site into site/out. The guide's pages are the repository's own Markdown, copied into
# site/docs first, each with the front matter Docusaurus reads; `blood` fences are spelled `rust`
# so the code is coloured.
set -eu
cd "$(dirname "$0")"
mkdir -p docs
front() {
    # front <source> <destination> <title> <position> <description>
    printf -- '---\ntitle: %s\nsidebar_position: %s\ndescription: %s\n---\n\n' "$3" "$4" "$5" > "$2"
    # The repository's own relative links, as the guide spells them.
    sed -e 's/^```blood$/```rust/' \
        -e 's#](docs/ROADMAP.md)#](/guide/roadmap)#g' \
        -e 's#](httparena/README.md)#](/guide/httparena)#g' \
        -e 's#](../httparena)#](/guide/httparena)#g' \
        -e 's#](../httparena/README.md)#](/guide/httparena)#g' \
        -e 's#](LICENSE)#](/guide/license)#g' \
        -e 's#](../LICENSE)#](/guide/license)#g' \
        -e 's#](../README.md)#](/guide/)#g' "$1" >> "$2"
}
front ../README.md docs/index.md "Akhal" 1 "Install Akhal, write a route, and see how it works."
front ../docs/ROADMAP.md docs/roadmap.md "Roadmap" 2 "What each version brings, and what is done."
front ../httparena/README.md docs/httparena.md "HttpArena entry" 3 "Akhal's entry in the HttpArena benchmark."
front ../LICENSE docs/license.md "License" 4 "The MIT licence."
npm run build -- --out-dir out
