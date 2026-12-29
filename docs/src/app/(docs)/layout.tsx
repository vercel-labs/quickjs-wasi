import { DocsLayout } from 'fumadocs-ui/layouts/docs';
import { Header } from '@/components/header';
import { source } from '@/lib/source';

export default function Layout({ children }: { children: React.ReactNode }) {
  return (
    <DocsLayout
      tree={source.pageTree}
      nav={{ component: <Header docs /> }}
      // Static exports can return HTML for Next's speculative RSC requests.
      sidebar={{ prefetch: false, collapsible: false }}
      searchToggle={{ enabled: false }}
      themeSwitch={{ enabled: false }}
      links={[{ text: 'Playground', url: '/' }]}
      containerProps={{ className: 'mx-auto max-w-[1448px]' }}
    >
      {children}
    </DocsLayout>
  );
}
