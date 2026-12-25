import { Section } from '../ui';

const points = [
  {
    title: 'Menus that are the menus',
    text: 'Every screen is laid out from the game’s own pictures, sizes and rules: title, world list, options, resource packs, pause, inventory. It looks like the game because it uses the same files.',
  },
  {
    title: 'The same world, from the seed',
    text: 'Terrain is a port of the game’s world generator, checked against the real game until the blocks match. Caves, ores, the Nether and the End are there; decoration is Falcon’s own approximation.',
  },
  {
    title: 'Nothing borrowed',
    text: 'Falcon contains no textures, sounds, data or code from Minecraft. The launcher reads the copy of the game you own and downloads the rest from Mojang, for your account.',
  },
];

export function Client() {
  return (
    <Section
      id="client"
      index="01"
      title="A client, not an emulator."
      lead="Falcon reimplements Minecraft: Java Edition’s client in C++20, one subsystem at a time, and checks it against the real game. Your copy of the game supplies the pictures and sounds; the program that draws them is Falcon’s."
    >
      <figure className="framed">
        <div className="window-bar mono">
          <span>falcon</span>
          <span>title screen</span>
        </div>
        <img src="/title.jpg" alt="Falcon’s title screen" width="1600" height="900" loading="lazy" />
        <figcaption>The title screen, drawn from your own game files.</figcaption>
      </figure>

      <ol className="rows">
        {points.map((p, i) => (
          <li className="row" key={p.title}>
            <span className="row-index mono">{String(i + 1).padStart(2, '0')}</span>
            <div>
              <h3>{p.title}</h3>
              <p>{p.text}</p>
            </div>
          </li>
        ))}
      </ol>
      <p className="note">The screens, the font and the sounds come from the copy of the game on your PC. What is on this page is Falcon’s own picture of it.</p>
    </Section>
  );
}
