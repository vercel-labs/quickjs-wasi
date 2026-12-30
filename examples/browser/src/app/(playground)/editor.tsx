'use client';

import dynamic from 'next/dynamic';

// Monaco's Vim bindings read window when the module loads.
export default dynamic(() => import('@/Playground'), {
  ssr: false,
  loading: () => <p className="min-h-96">Loading the browser playground…</p>,
});
