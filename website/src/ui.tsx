import type { ReactNode } from 'react';
import { Arrow } from './icons';

// A page section: the index and the heading sit in a left column, the content in a right one.
// On a phone the two stack.
export function Section({
  id,
  index,
  title,
  lead,
  alt = false,
  children,
}: {
  id?: string;
  index: string;
  title: ReactNode;
  lead?: ReactNode;
  alt?: boolean;
  children: ReactNode;
}) {
  return (
    <section className={alt ? 'sec sec-alt' : 'sec'} id={id} aria-labelledby={id ? `${id}-title` : undefined}>
      <div className="container sec-grid">
        <header className="sec-head">
          <span className="sec-index mono">{index}</span>
          <h2 id={id ? `${id}-title` : undefined}>{title}</h2>
          {lead ? <p className="sec-lead">{lead}</p> : null}
        </header>
        <div className="sec-body">{children}</div>
      </div>
    </section>
  );
}

type BtnProps = {
  href: string;
  children: ReactNode;
  variant?: 'primary' | 'ghost' | 'text';
  download?: boolean;
  external?: boolean;
  className?: string;
};

export function Btn({ href, children, variant = 'primary', download = false, external = false, className = '' }: BtnProps) {
  const ext = external ? { target: '_blank', rel: 'noreferrer' } : {};
  if (variant === 'text') {
    return (
      <a className={`text-link ${className}`} href={href} {...ext}>
        {children}
        <Arrow />
      </a>
    );
  }
  return (
    <a className={`btn btn-${variant} ${className}`} href={href} {...(download ? { download: true } : {})} {...ext}>
      {children}
    </a>
  );
}

// One bar of a measurement, drawn to a shared scale. The value is also in the label for screen readers.
export function Bar({
  label,
  value,
  decimals = 0,
  suffix,
  scale,
  falcon = false,
  note,
}: {
  label: string;
  value: number;
  decimals?: number;
  suffix: string;
  scale: number;
  falcon?: boolean;
  note?: string;
}) {
  const width = Math.max(2, Math.min(100, (value / scale) * 100));
  const shown = `${value.toFixed(decimals)}${suffix}`;
  return (
    <div className="bar">
      <div className="bar-top">
        <span className="bar-label">{label}</span>
        <span className="bar-value mono">{shown}</span>
      </div>
      <div className="bar-track" role="img" aria-label={`${label}: ${shown}`}>
        <span className={falcon ? 'bar-fill falcon' : 'bar-fill'} style={{ width: `${width}%` }} />
      </div>
      {note ? <p className="bar-note">{note}</p> : null}
    </div>
  );
}
