'use client';

import { useSearchContext } from 'fumadocs-ui/contexts/search';
import { ChevronDown, Search } from 'lucide-react';
import { Menu as ProductMenu } from '@base-ui/react/menu';
import { usePathname } from 'next/navigation';

export function Header() {
  const { setOpenSearch, hotKey } = useSearchContext();
  const pathname = usePathname();
  const isApi = pathname === '/api' || pathname === '/api/';

  return (
    <header className="fixed inset-x-0 top-0 z-40 mx-auto flex h-16 max-w-[1448px] items-center gap-3 bg-background px-4 text-sm max-[360px]:gap-2 max-[360px]:px-2 sm:gap-6 sm:px-6">
      <div className="flex items-center gap-2 text-xl leading-none font-semibold tracking-[-0.05em] text-white sm:text-[24.4px]">
        <a href="https://vercel.com/labs" className="flex items-center gap-1.5">
          <svg width="20" height="18" viewBox="0 0 20 18" aria-hidden="true">
            <path fill="currentColor" d="M10 0 20 18H0Z" />
          </svg>
          Labs
        </a>
        <span className="font-normal text-neutral-600" aria-hidden="true">
          /
        </span>
        <a href="/">quickjs-wasi</a>
        <ProductMenu.Root>
          <ProductMenu.Trigger
            aria-label="Project links"
            className="-ml-2 grid size-6 cursor-pointer place-items-center"
          >
            <ChevronDown size={14} />
          </ProductMenu.Trigger>
          <ProductMenu.Portal>
            <ProductMenu.Positioner sideOffset={10} className="z-50">
              <ProductMenu.Popup className="min-w-44 rounded-xl border bg-card p-1 text-sm shadow-xl">
                {[
                  ['Playground', '/'],
                  ['Documentation', '/getting-started/'],
                  ['API reference', '/api/'],
                ].map(([label, href]) => (
                  <ProductMenu.LinkItem
                    key={href}
                    href={href}
                    className="block rounded-lg px-3 py-2 data-highlighted:bg-accent"
                  >
                    {label}
                  </ProductMenu.LinkItem>
                ))}
              </ProductMenu.Popup>
            </ProductMenu.Positioner>
          </ProductMenu.Portal>
        </ProductMenu.Root>
      </div>
      <nav className="hidden items-center gap-6 text-muted-foreground md:flex">
        <a
          aria-current={pathname !== '/' && !isApi ? 'true' : undefined}
          className="hover:text-foreground aria-[current=true]:text-foreground"
          href="/getting-started/"
        >
          Docs
        </a>
        <a
          aria-current={isApi ? 'page' : undefined}
          className="hover:text-foreground aria-[current=page]:text-foreground"
          href="/api/"
        >
          API
        </a>
      </nav>
      <button
        type="button"
        aria-label="Search docs"
        onClick={() => setOpenSearch(true)}
        className="ml-auto flex h-9 cursor-pointer items-center justify-between gap-8 rounded-lg sm:w-36 sm:border sm:pr-1.5 sm:pl-3 sm:hover:bg-card"
      >
        <Search className="size-4 sm:hidden" />
        <span className="hidden sm:inline">Search...</span>
        <kbd className="hidden rounded-md border px-1.5 py-0.5 font-sans text-xs sm:block">
          {hotKey.map(({ display }, i) => (
            <span key={i}>{display}</span>
          ))}
        </kbd>
      </button>
      <a
        href="https://www.npmjs.com/package/quickjs-wasi"
        aria-label="npm"
        className="header-icon [--highlight:#c12127]"
      >
        <svg
          viewBox="0 0 16 16"
          width="16"
          height="16"
          fill="currentColor"
          aria-hidden="true"
        >
          <path d="M0,16V0H16V16ZM3,3V13H8V5h3v8h2V3Z" />
          <path className="npm-letter" d="M3,3H13V13H11V5H8v8H3Z" />
        </svg>
      </a>
      <a
        href="https://github.com/vercel-labs/quickjs-wasi"
        aria-label="GitHub"
        className="header-icon"
      >
        <svg
          viewBox="0 0 16 16"
          width="16"
          height="16"
          fill="currentColor"
          aria-hidden="true"
        >
          <path d="M8 0C3.58 0 0 3.58 0 8c0 3.54 2.29 6.53 5.47 7.59.4.07.55-.17.55-.38 0-.19-.01-.82-.01-1.49-2.01.37-2.53-.49-2.69-.94-.09-.23-.48-.94-.82-1.13-.28-.15-.68-.52-.01-.53.63-.01 1.08.58 1.23.82.72 1.21 1.87.87 2.33.66.07-.52.28-.87.51-1.07-1.78-.2-3.64-.89-3.64-3.95 0-.87.31-1.59.82-2.15-.08-.2-.36-1.02.08-2.12 0 0 .67-.21 2.2.82.64-.18 1.32-.27 2-.27.68 0 1.36.09 2 .27 1.53-1.04 2.2-.82 2.2-.82.44 1.1.16 1.92.08 2.12.51.56.82 1.27.82 2.15 0 3.07-1.87 3.75-3.65 3.95.29.25.54.73.54 1.48 0 1.07-.01 1.93-.01 2.2 0 .21.15.46.55.38A8.013 8.013 0 0016 8c0-4.42-3.58-8-8-8z" />
        </svg>
      </a>
    </header>
  );
}
