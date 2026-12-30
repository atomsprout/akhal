#!/bin/sh
# Builds the site into site/out. The guide's pages are the repository's own Markdown, copied into
# site/docs first, each with the front matter Docusaurus reads; `blood` fences are spelled `rust`
# so the code is coloured.
set -eu
cd "$(dirname "$0")"
mkdir -p docs
cp ../docs/architecture.svg docs/
front() {
    # front <source> <destination> <title> <position> <description>
    printf -- '---\ntitle: "%s"\nsidebar_position: %s\ndescription: "%s"\n---\n\n' "$3" "$4" "$5" > "$2"
    # The skill has front matter of its own, which goes. Links to a page of the site become links
    # within it, and links to any other file of the repository lead to GitHub.
    awk 'NR == 1 && /^---$/ { skip = 1; next } skip { if (/^---$/) skip = 0; next } { print }' "$1" | sed -E \
        -e 's/^( *)```blood$/\1```rust/' \
        -e 's#\]\(docs/architecture\.svg\)#](./architecture.svg)#' \
        -e 's#\]\((\.\./)?README\.md\)#](/guide/)#g' \
        -e 's#\]\((\.\./)?(docs/)?GUIDE\.md(\#[^)]*)?\)#](/guide/guide\3)#g' \
        -e 's#\]\((\.\./)?(docs/)?DEPLOY\.md(\#[^)]*)?\)#](/guide/deploy\3)#g' \
        -e 's#\]\((\.\./)?(docs/)?ROADMAP\.md\)#](/guide/roadmap)#g' \
        -e 's#\]\((\.\./)?httparena(/README\.md|/)?\)#](/guide/httparena)#g' \
        -e 's#\]\((\.\./)?LICENSE\)#](/guide/license)#g' \
        -e 's#\]\((\.\./)?skills/akhal(/SKILL\.md)?\)#](/guide/ai)#g' \
        -e 's#\]\((\.\./)?((examples|bench|tests|src)[^)]*|AGENTS\.md)\)#](https://github.com/atomsprout/akhal/blob/main/\2)#g' >> "$2"
}
front ../README.md docs/index.md "Start" 1 "Install Akhal, write a route, and see how it works."
front ../docs/GUIDE.md docs/guide.md "The guide" 2 "The whole of Akhal: routes, context, bodies, waiting, streaming, protocols, tests."
front ../docs/DEPLOY.md docs/deploy.md "Running it" 3 "Containers, systemd, TLS and HTTP/3."
front ../skills/akhal/SKILL.md docs/ai.md "Writing with an AI" 4 "What a coding agent has to know to write an application with Akhal."
# The skill speaks to the model. A person who reads the page is told first what to do with it.
awk '{ print } /^# / && !done { done = 1
    print "\n:::tip For you\n"
    print "Give your agent <https://akhal.dev/llms-full.txt>, or copy"
    print "[`skills/akhal`](https://github.com/atomsprout/akhal/tree/main/skills/akhal) to `.claude/skills/akhal`"
    print "in your project for Claude Code. What follows is that skill, written for the model.\n"
    print ":::" }' docs/ai.md > docs/ai.tmp && mv docs/ai.tmp docs/ai.md
front ../docs/ROADMAP.md docs/roadmap.md "Roadmap" 5 "What is done, what it measures, and what comes next."
front ../httparena/README.md docs/httparena.md "HttpArena entry" 6 "Akhal's entry in the HttpArena benchmark."
front ../LICENSE docs/license.md "License" 7 "The MIT licence."
npm run build -- --out-dir out
# The first page is plain HTML, which the build looks for no files in.
cp ../docs/architecture.svg out/
node llms.mjs out
