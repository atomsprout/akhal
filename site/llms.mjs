// Writes llms.txt, an index for language models, and llms-full.txt, the guide and the examples in one
// file, into the directory given: node llms.mjs out
import { readFileSync, writeFileSync } from 'node:fs'

const root = new URL('../', import.meta.url)
const read = path => readFileSync(new URL(path, root), 'utf8').trim()
const out = process.argv[2]
const site = 'https://akhal.dev'
const source = 'https://github.com/atomsprout/akhal/blob/main/'

const examples = [
  ['hello', 'routes, middleware, typed JSON'],
  ['notes', 'a JSON API over SQLite, through tasks in helper processes'],
  ['login', 'passwords, signed session cookies, routes behind a login'],
  ['upload', 'multipart forms, files on disk, static files'],
  ['events', 'server-sent events, a streamed body, a WebSocket, requests to other servers'],
]

const intro = `# Akhal

> Akhal is an Express-style HTTP framework for the Blood programming language, for Linux: HTTP/1.1,
> HTTP/2, HTTP/3, WebSocket, server-sent events, gRPC and TLS 1.3 from one \`serve\`. It is a prototype.
`

writeFileSync(`${out}/llms.txt`, `${intro}
Neither Akhal nor Blood is likely to be in your training data. Read llms-full.txt before writing code: it
holds everything below in one file.

## Documentation

- [Everything in one file](${site}/llms-full.txt)
- [Overview and installation](${site}/guide/): package.blood, the first program
- [The guide](${site}/guide/guide): the whole API
- [Running it](${site}/guide/deploy): containers, systemd, TLS
- [Skill for coding agents](${source}skills/akhal/SKILL.md)

## Examples

${examples.map(([name, what]) => `- [${name}](${source}examples/${name}/main.blood): ${what}`).join('\n')}

## Optional

- [Roadmap and measurements](${site}/guide/roadmap)
- [Blood, the language](https://github.com/anomalyco/blood)
`)

// The speed section and the licence say nothing about how to write an application.
const readme = read('README.md').replace(/^!\[.*\n\n/m, '').replace(/^# Akhal\n/, '').split('\n## Speed')[0].split('\n## Develop')[0].trim()
const skill = read('skills/akhal/SKILL.md').replace(/^---[\s\S]*?\n---\n/, '').replace(/^\s*# .*\n/, '').trim()
const parts = [
  intro.trim(),
  readme,
  '# Advice for language models\n\n' + skill,
  read('docs/GUIDE.md'),
  read('docs/DEPLOY.md'),
  ...examples.map(([name, what]) => `# Example: ${name}\n\n${what[0].toUpperCase()}${what.slice(1)}.\n\n`
    + `\`examples/${name}/package.blood\` (in this repository Akhal is beside it; elsewhere it needs the \`source\` and \`grants\` above):\n\n`
    + `\`\`\`blood\n${read(`examples/${name}/package.blood`)}\n\`\`\`\n\n`
    + `\`examples/${name}/main.blood\`:\n\n\`\`\`blood\n${read(`examples/${name}/main.blood`)}\n\`\`\``),
  `# Example: deploy\n\n\`\`\`dockerfile\n${read('examples/deploy/Dockerfile')}\n\`\`\``,
]
// Links between files of the repository, as links to it.
const text = parts.join('\n\n').replace(/\]\((?:\.\.\/)?((?:docs|examples|skills|httparena)\/[^)#]*|AGENTS\.md|LICENSE)\)/g, `](${source}$1)`)
writeFileSync(`${out}/llms-full.txt`, text + '\n')
writeFileSync(`${out}/robots.txt`, `User-agent: *\nAllow: /\nSitemap: ${site}/sitemap.xml\n`)
