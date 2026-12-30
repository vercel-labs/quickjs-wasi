import { RootProvider } from 'fumadocs-ui/provider/next';
import { GeistSans } from 'geist/font/sans';
import { GeistMono } from 'geist/font/mono';
import '@/index.css';

export const metadata = { icons: { icon: '/favicon.svg' } };

export default function Layout({ children }: { children: React.ReactNode }) {
  return (
    <html
      lang="en"
      className={`dark ${GeistSans.variable} ${GeistMono.variable}`}
    >
      <body id="top" className="min-h-screen pt-16 antialiased">
        <RootProvider
          theme={{ enabled: false }}
          search={{ options: { type: 'static', api: '/search.json' } }}
        >
          {children}
        </RootProvider>
      </body>
    </html>
  );
}
