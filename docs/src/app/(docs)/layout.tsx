import { RootProvider } from 'fumadocs-ui/provider/next';
import { DocsLayout } from 'fumadocs-ui/layouts/docs';
import { GeistSans } from 'geist/font/sans';
import { GeistMono } from 'geist/font/mono';
import { source } from '@/lib/source';
import './docs.css';

export default function Layout({ children }: { children: React.ReactNode }) {
  return (
    <html
      lang="en"
      className={`${GeistSans.variable} ${GeistMono.variable}`}
      suppressHydrationWarning
    >
      <body className="flex min-h-screen flex-col">
        <RootProvider
          search={{ options: { type: 'static', api: '/search.json' } }}
        >
          <DocsLayout
            tree={source.pageTree}
            // Static exports can return HTML for Next's speculative RSC requests.
            sidebar={{ prefetch: false }}
            nav={{ title: 'quickjs-wasi', url: '/' }}
            githubUrl="https://github.com/vercel-labs/quickjs-wasi"
            links={[{ text: 'Playground', url: '/' }]}
          >
            {children}
          </DocsLayout>
        </RootProvider>
      </body>
    </html>
  );
}
