import { REPO, faq, missing, steps } from '../data';
import { Arrow } from '../icons';
import { Section } from '../ui';

export function Start() {
  return (
    <Section
      id="start"
      index="06"
      title="Three steps. You bring the game you own."
      lead="Falcon ships no Minecraft files. The launcher signs you in, checks the account and fetches what the client needs, then starts it."
    >
      <ol className="rows">
        {steps.map((s) => (
          <li className="row" key={s.n}>
            <span className="row-index mono">{s.n}</span>
            <div>
              <h3>{s.title}</h3>
              <p>{s.text}</p>
            </div>
          </li>
        ))}
      </ol>

      <dl className="facts">
        <div>
          <dt>Runs on</dt>
          <dd>Windows 10 &amp; 11, and Linux with glibc 2.35 or newer.</dd>
        </div>
        <div>
          <dt>Needs</dt>
          <dd>A Microsoft account that owns Minecraft: Java Edition, and a copy of the game’s files the launcher can download.</dd>
        </div>
        <div>
          <dt>Never</dt>
          <dd>Java, a JVM, an account of its own, or any Minecraft file inside this repository.</dd>
        </div>
      </dl>
    </Section>
  );
}

export function Status() {
  return (
    <Section
      id="status"
      index="07"
      alt
      title="Not finished."
      lead="Falcon is usable, but it is not the whole game yet. This is what is missing, so that nobody is surprised."
    >
      <ul className="missing">
        {missing.map((m) => (
          <li key={m}>{m}</li>
        ))}
      </ul>
      <p className="note">
        Shader packs are <strong>not finished</strong>: they render much further than before, but expect a preview, not a finished engine.
      </p>
      <p className="note">
        <a className="text-link" href={`${REPO}#readme`} target="_blank" rel="noreferrer">
          The complete list is in the README
          <Arrow />
        </a>
      </p>
    </Section>
  );
}

export function Faq() {
  return (
    <Section id="faq" index="08" alt title="Questions." lead="Short answers. Anything longer is in the repository’s documentation.">
      <div className="faq-list">
        {faq.map((f) => (
          <details key={f.q}>
            <summary>{f.q}</summary>
            <p>{f.a}</p>
          </details>
        ))}
      </div>
    </Section>
  );
}
