'use client';

import { Menu } from '@base-ui/react/menu';
import { Check, ChevronDown, Copy } from 'lucide-react';
import { useEffect, useState } from 'react';

export function PageActions({
  path,
  markdown,
}: {
  path: string;
  markdown: string;
}) {
  const [status, setStatus] = useState('');
  useEffect(() => {
    if (!status) return;
    const timeout = setTimeout(() => setStatus(''), 2000);
    return () => clearTimeout(timeout);
  }, [status]);

  async function copy(text: string) {
    try {
      await navigator.clipboard.writeText(text);
      setStatus('Copied');
    } catch {
      setStatus('Copy failed');
    }
  }

  return (
    <div className="mt-1.5 flex h-9 shrink-0 items-stretch rounded-lg border text-sm font-medium">
      <button
        className="hidden cursor-pointer items-center gap-2 rounded-l-lg px-3 hover:bg-accent sm:flex"
        onClick={() => copy(markdown)}
      >
        {status === 'Copied' ? <Check size={15} /> : <Copy size={15} />}
        {status || 'Copy page'}
      </button>
      <span aria-live="polite" className="sr-only">
        {status}
      </span>
      <Menu.Root>
        <Menu.Trigger
          aria-label="Page actions"
          className="grid w-9 cursor-pointer place-items-center rounded-lg hover:bg-accent sm:rounded-l-none sm:border-l"
        >
          <ChevronDown size={16} />
        </Menu.Trigger>
        <Menu.Portal>
          <Menu.Positioner align="end" sideOffset={6} className="z-50">
            <Menu.Popup className="min-w-44 rounded-xl border bg-card p-1 text-sm shadow-xl *:block *:cursor-pointer *:rounded-lg *:px-3 *:py-2 *:data-highlighted:bg-accent">
              <Menu.Item onClick={() => copy(markdown)}>
                Copy Markdown
              </Menu.Item>
              <Menu.Item onClick={() => copy(window.location.href)}>
                Copy link
              </Menu.Item>
              <Menu.LinkItem
                href={`https://github.com/vercel-labs/quickjs-wasi/blob/main/examples/browser/content/docs/${path}`}
              >
                View source ↗
              </Menu.LinkItem>
            </Menu.Popup>
          </Menu.Positioner>
        </Menu.Portal>
      </Menu.Root>
    </div>
  );
}
