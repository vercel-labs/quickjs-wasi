import Playground from './editor';
import { Header } from '@/components/header';

export const metadata = {
  title: 'quickjs-wasi · Playground and documentation',
  description:
    'Try QuickJS in your browser and learn how to save and restore a VM.',
};

export default function Home() {
  return (
    <>
      <Header />
      <main className="mx-auto max-w-4xl px-5 py-10 sm:py-14">
        <h1
          className="text-5xl tracking-tight"
          style={{ fontFamily: "'Geist Pixel', monospace" }}
        >
          quickjs-wasi
        </h1>
        <p className="mt-4 max-w-xl text-lg text-muted-foreground">
          Run JavaScript in an isolated WebAssembly VM. Save its state,
          including pending promises, and resume it in another process.
        </p>
        <div className="my-6 flex flex-wrap items-center gap-4 text-sm">
          <a
            className="rounded-lg bg-primary px-4 py-2 font-medium text-primary-foreground"
            href="/getting-started/"
          >
            Get started →
          </a>
          <code className="font-mono text-muted-foreground">
            npm install quickjs-wasi
          </code>
        </div>
        <section aria-label="Browser playground">
          <Playground />
        </section>
        <p className="mt-4 text-sm text-muted-foreground">
          Each run starts a new VM in your browser. Enable an{' '}
          <a className="underline underline-offset-4" href="/extensions/">
            extension
          </a>{' '}
          to try additional Web APIs.
        </p>
        <nav
          aria-label="Guides"
          className="mt-10 grid gap-5 border-t pt-6 sm:grid-cols-3"
        >
          <a href="/host-functions/">Host functions →</a>
          <a href="/snapshots/">Snapshot and restore →</a>
          <a href="/checkpoints/">Compact checkpoints →</a>
        </nav>
      </main>
    </>
  );
}
