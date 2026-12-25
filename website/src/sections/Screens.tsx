import { shots } from '../data';
import { Section } from '../ui';

// Four screenshots of the client itself, all shown at once: no carousel to operate.
export function Screens() {
  const [world, valley, chasm, title] = [shots[0], shots[1], shots[2], shots[3]];
  const shot = (s: (typeof shots)[number], width: number, height: number, lazy = true) => (
    <figure className="shot">
      <img src={s.src} alt={s.alt} width={width} height={height} loading={lazy ? 'lazy' : 'eager'} draggable={false} />
      <figcaption>{s.caption}</figcaption>
    </figure>
  );

  return (
    <Section
      id="screens"
      index="03"
      title="Screenshots from Falcon."
      lead="Taken from the client itself, with the menus and the world read from the game’s files on the player’s PC. Nothing retouched, no other game."
    >
      <div className="shots">
        {shot(world, 1280, 720, false)}
        {shot(valley, 1920, 803)}
        <div className="shots-pair">
          {shot(chasm, 1920, 803)}
          {shot(title, 1600, 900)}
        </div>
      </div>
      <p className="note">Captured hidden, with the HUD hidden for the wide shots.</p>
    </Section>
  );
}
