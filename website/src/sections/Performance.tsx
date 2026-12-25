import { REPO, caveats, downloads, memory, memoryRatio, startup, startupRatio } from '../data';
import { Bar, Section } from '../ui';

export function Performance() {
  return (
    <Section
      id="performance"
      index="04"
      alt
      title={
        <>
          About {startupRatio.toFixed(1)}× faster to a world.
          <br />
          About {memoryRatio.toFixed(1)}× less memory.
        </>
      }
      lead={
        <>
          Falcon and the vanilla Java client, 26.3, in the same world with the same seed at render distance 8 on one PC. These are start-up time and memory.{' '}
          <strong>Frame rate was not compared</strong>, and vanilla does more work than Falcon does.
        </>
      }
    >
      <div className="charts">
        <div className="chart">
          <h3>From starting the program to being in the world</h3>
          <p className="chart-spec mono">Seconds · lower is better</p>
          <Bar label="Vanilla 26.3" value={startup.vanilla.seconds} decimals={1} suffix=" s" scale={startup.scale} note={`Two runs: ${startup.vanilla.runs}.`} />
          <Bar label="Falcon, first start" value={startup.falconFirst.seconds} decimals={1} suffix=" s" scale={startup.scale} falcon note={`Three runs: ${startup.falconFirst.runs}.`} />
          <Bar label="Falcon, later starts" value={startup.falconLater.seconds} decimals={1} suffix=" s" scale={startup.scale} falcon note={`Two runs: ${startup.falconLater.runs}.`} />
        </div>

        <div className="chart">
          <h3>Memory 30 seconds after the world is ready</h3>
          <p className="chart-spec mono">Megabytes · lower is better</p>
          <Bar label="Vanilla 26.3, render distance 8" value={memory.vanilla.mb} suffix=" MB" scale={memory.scale} note={`One run. Private memory ${memory.vanilla.privateMb} MB.`} />
          <Bar label="Falcon, render distance 8" value={memory.falcon.mb} suffix=" MB" scale={memory.scale} falcon note={`Three runs. Private memory ${memory.falcon.privateMb} MB.`} />
          <Bar
            label="Falcon, render distance 16"
            value={memory.falcon16.mb}
            suffix=" MB"
            scale={memory.scale}
            falcon
            note={`One run. Private memory ${memory.falcon16.privateMb} MB. Vanilla was not measured at 16.`}
          />
        </div>
      </div>

      <dl className="figures">
        <div>
          <dt className="mono">−33%</dt>
          <dd>GPU time of the world pass at render distance 32, against Falcon’s own earlier renderer. CPU time −36%, the same pictures.</dd>
        </div>
        <div>
          <dt className="mono">{downloads[0].size}</dt>
          <dd>The Windows launcher, with the client inside it.</dd>
        </div>
        <div>
          <dt className="mono">2.4 MB</dt>
          <dd>The data tables the launcher downloads. They hold numbers, shapes and facts, no textures, sounds or code.</dd>
        </div>
      </dl>

      <details className="notes">
        <summary>How this was measured, and what it does not show</summary>
        <ul>
          {caveats.map((c) => (
            <li key={c.title}>
              <strong>{c.title}</strong> {c.text}
            </li>
          ))}
        </ul>
        <p>
          The scripts, raw numbers and method are in the repository: <a href={`${REPO}/blob/main/docs/vs-vanilla.md`}>docs/vs-vanilla.md</a> and{' '}
          <a href={`${REPO}/blob/main/docs/performance.md`}>docs/performance.md</a>.
        </p>
      </details>
    </Section>
  );
}
