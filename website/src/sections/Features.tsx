import { features } from '../data';
import { Section } from '../ui';

export function Features() {
  return (
    <Section
      id="features"
      index="02"
      alt
      title="What is already working."
      lead={
        <>
          Falcon’s own subsystems, and where the game has a rule, Falcon follows it. What is still missing is in the <a className="inline-link" href="#status">status section</a>.
        </>
      }
    >
      <ol className="rows rows-wide">
        {features.map((f, i) => (
          <li className="row" key={f.title}>
            <span className="row-index mono">{String(i + 1).padStart(2, '0')}</span>
            <div>
              <h3>
                {f.title}
                {f.flag ? <span className="flag mono">{f.flag}</span> : null}
              </h3>
              <p>{f.text}</p>
            </div>
          </li>
        ))}
      </ol>
    </Section>
  );
}
