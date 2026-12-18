/** Provides the typed application component used by Nextra's shared MDX entry. */
import type { AppProps } from 'next/app'

/** Renders the active documentation page with its supplied properties. */
export default function App({ Component, pageProps }: AppProps) {
  return <Component {...pageProps} />
}
