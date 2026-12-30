import { notFound } from 'next/navigation';
import { DocsBody, DocsPage, DocsTitle } from 'fumadocs-ui/page';
import defaultComponents from 'fumadocs-ui/mdx';
import { source } from '@/lib/source';
import { PageActions } from '@/components/page-actions';
import { CircleArrowUp } from 'lucide-react';

export function generateStaticParams() {
  return source.generateParams();
}

type Props = { params: Promise<{ slug: string[] }> };

async function getPage({ params }: Props) {
  return source.getPage((await params).slug) ?? notFound();
}

export async function generateMetadata(props: Props) {
  const { data } = await getPage(props);
  return {
    title: `${data.title} · quickjs-wasi`,
    description: data.description,
  };
}

export default async function Page(props: Props) {
  const { data, path } = await getPage(props);
  const Content = data.body;
  return (
    <DocsPage
      toc={data.toc}
      tableOfContent={{
        footer: data.toc.length ? (
          <a
            href="#top"
            className="mt-6 flex items-center gap-2 border-t pt-4 text-sm"
          >
            <CircleArrowUp size={16} /> Scroll to top
          </a>
        ) : undefined,
      }}
    >
      <div className="mb-4 flex items-start justify-between gap-4 md:mb-8">
        <DocsTitle>{data.title}</DocsTitle>
        <PageActions
          key={path}
          path={path}
          markdown={await data.getText('raw')}
        />
      </div>
      <DocsBody>
        <Content components={defaultComponents} />
      </DocsBody>
    </DocsPage>
  );
}
