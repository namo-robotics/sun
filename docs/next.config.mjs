import nextra from 'nextra'
import { createHighlighter } from './scripts/highlighter.mjs'

const withNextra = nextra({
  theme: 'nextra-theme-docs',
  themeConfig: './theme.config.tsx',
  mdxOptions: {
    rehypePrettyCodeOptions: {
      getHighlighter: createHighlighter,
    },
  },
})

export default withNextra({
  output: 'export',
  // Development and production builds can run at the same time.
  distDir: process.env.NODE_ENV === 'production' ? '.next' : '.next-dev',
  // Nextra shares navigation data between server and client compilation in memory.
  // Separate webpack workers leave the client sidebar with an empty page map.
  experimental: { webpackBuildWorker: false, cpus: 2 },
  /** Disables production build caching to limit memory used by generated API pages. */
  webpack(config, { dev }) {
    // Avoid retaining cached compilations of the generated API pages.
    if (!dev) config.cache = false
    return config
  },
  images: {
    unoptimized: true,
  },
  basePath: process.env.NODE_ENV === 'production' ? '/sun' : '',
  trailingSlash: true,
})
