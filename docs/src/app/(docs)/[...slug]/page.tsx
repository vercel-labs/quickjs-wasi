import { notFound } from 'next/navigation';
import { DocsBody, DocsPage, DocsTitle } from 'fumadocs-ui/page';
import defaultComponents from 'fumadocs-ui/mdx';
import { source } from '@/lib/source';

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
  const { data } = await getPage(props);
  const Content = data.body;
  return (
    <DocsPage toc={data.toc}>
      <DocsTitle>{data.title}</DocsTitle>
      <DocsBody>
        <Content components={defaultComponents} />
      </DocsBody>
    </DocsPage>
  );
}
