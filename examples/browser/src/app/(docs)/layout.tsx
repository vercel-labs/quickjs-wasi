import { DocsLayout } from 'fumadocs-ui/layouts/docs';
import { SidebarTrigger } from 'fumadocs-ui/components/sidebar/base';
import { Menu, SquarePlay } from 'lucide-react';
import { Header } from '@/components/header';
import { source } from '@/lib/source';

export default function Layout({ children }: { children: React.ReactNode }) {
  return (
    <DocsLayout
      tree={source.pageTree}
      nav={{
        component: (
          <>
            <Header />
            <SidebarTrigger
              aria-label="Documentation menu"
              className="sticky top-16 z-20 flex h-14 items-center gap-2 border-b bg-background px-6 text-sm [grid-area:header] md:hidden"
            >
              <Menu size={18} /> Menu
            </SidebarTrigger>
          </>
        ),
      }}
      // Static exports can return HTML for Next's speculative RSC requests.
      sidebar={{ prefetch: false, collapsible: false }}
      links={[
        {
          text: 'Playground',
          url: '/',
          icon: <SquarePlay aria-hidden="true" />,
        },
      ]}
      searchToggle={{ enabled: false }}
      themeSwitch={{ enabled: false }}
      containerProps={{ className: 'mx-auto max-w-[1448px]' }}
    >
      {children}
    </DocsLayout>
  );
}
