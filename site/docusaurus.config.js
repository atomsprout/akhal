// The project's site at https://akhal.dev, built by site/build.sh and published to GitHub Pages
// by .github/workflows/pages.yml. The guide's pages are the repository's own Markdown, copied
// into docs/ by that script; the blog and the first page live here.

// The first page's colours for code, in the guide as well.
const code = {
  plain: { color: '#e6dfd9', backgroundColor: '#0d0b0b' },
  styles: [
    { types: ['keyword', 'boolean', 'operator-keyword'], style: { color: '#ff5a6c' } },
    { types: ['string', 'char', 'number', 'attr-value'], style: { color: '#d8a24a' } },
    { types: ['class-name', 'builtin', 'type-definition'], style: { color: '#f3b9b4' } },
    { types: ['function', 'function-definition', 'macro'], style: { color: '#ffffff' } },
    { types: ['comment'], style: { color: '#8a807c' } },
    { types: ['punctuation', 'operator'], style: { color: '#a89f9a' } },
  ],
}

/** @type {import('@docusaurus/types').Config} */
export default {
  title: 'Akhal',
  tagline: 'An Express-style HTTP framework for Blood, built for speed.',
  favicon: 'favicon.svg',
  url: 'https://akhal.dev',
  baseUrl: '/',
  organizationName: 'atomsprout',
  projectName: 'akhal',
  onBrokenLinks: 'throw',
  onBrokenMarkdownLinks: 'warn',
  i18n: { defaultLocale: 'en', locales: ['en'] },
  // `.md` is the repository's own Markdown, which GitHub shows too, and not MDX.
  markdown: { format: 'detect', mermaid: false },
  presets: [
    ['classic', {
      docs: {
        path: 'docs',
        routeBasePath: 'guide',
        sidebarPath: './sidebars.js',
        editUrl: 'https://github.com/atomsprout/akhal/tree/main/',
      },
      blog: {
        path: 'blog',
        routeBasePath: 'blog',
        blogTitle: 'The Akhal blog',
        blogDescription: 'What is being built, and what the numbers say.',
        showReadingTime: true,
        feedOptions: { type: 'all', title: 'Akhal', copyright: 'MIT licensed.' },
        onUntruncatedBlogPosts: 'ignore',
      },
      theme: { customCss: './src/css/custom.css' },
    }],
  ],
  themeConfig: {
    image: 'favicon.svg',
    colorMode: { defaultMode: 'dark', disableSwitch: true, respectPrefersColorScheme: false },
    navbar: {
      title: 'Akhal',
      logo: { alt: 'Akhal', src: 'favicon.svg' },
      items: [
        { to: '/guide/', label: 'Start', position: 'left', activeBaseRegex: '^/guide/$' },
        { to: '/guide/guide', label: 'Guide', position: 'left' },
        { to: '/guide/ai', label: 'With an AI', position: 'left' },
        { to: '/guide/roadmap', label: 'Roadmap', position: 'left' },
        { to: '/blog', label: 'Blog', position: 'left' },
        { to: '/guide/httparena', label: 'HttpArena', position: 'left' },
        { href: 'https://github.com/atomsprout/akhal', label: 'GitHub', position: 'right' },
      ],
    },
    footer: {
      style: 'dark',
      links: [
        {
          title: 'Docs',
          items: [
            { label: 'Start', to: '/guide/' },
            { label: 'Guide', to: '/guide/guide' },
            { label: 'Running it', to: '/guide/deploy' },
            { label: 'With an AI', to: '/guide/ai' },
            { label: 'Roadmap', to: '/guide/roadmap' },
            { label: 'HttpArena entry', to: '/guide/httparena' },
          ],
        },
        {
          title: 'More',
          items: [
            { label: 'Blog', to: '/blog' },
            { label: 'llms.txt', href: 'https://akhal.dev/llms.txt' },
            { label: 'GitHub', href: 'https://github.com/atomsprout/akhal' },
            { label: 'Blood', href: 'https://github.com/anomalyco/blood' },
          ],
        },
      ],
      copyright: 'MIT licensed. A prototype: APIs will change.',
    },
    prism: {
      theme: code,
      darkTheme: code,
      additionalLanguages: ['rust', 'bash', 'json', 'toml'],
    },
  },
  plugins: [
    // Lets a page hold its markup as plain HTML, which `?raw` imports as a string.
    () => ({
      name: 'akhal-raw-html',
      configureWebpack: () => ({
        module: { rules: [{ resourceQuery: /raw/, type: 'asset/source' }] },
      }),
    }),
  ],
}
