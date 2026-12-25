import { downloads, downloadUrl } from '../data';
import { Download as DownloadIcon } from '../icons';

// The download band lists the files of the latest GitHub release (releases/latest), so no link here points at a version that is not published.
export function DownloadBand() {
  return (
    <section className="dl-band" id="download" aria-labelledby="download-title">
      <div className="container">
        <div className="sec-grid">
          <header className="sec-head">
            <span className="sec-index mono">09</span>
            <h2 id="download-title">Take the client.</h2>
            <p className="sec-lead">Free and open source. The launcher carries the client, so there is one file per system. Linux comes with a SHA-256 file.</p>
          </header>

          <div className="sec-body">
            <div className="dl-table">
              {downloads.map((d) => (
                <div className="dl" key={d.id}>
                  <div className="dl-main">
                    <h3>{d.platform}</h3>
                    <p className="dl-systems">{d.systems}</p>
                    <p className="dl-note">{d.note}</p>
                  </div>
                  <div className="dl-file">
                    <a className="mono" href={downloadUrl(d.file)} download>
                      {d.file}
                    </a>
                    <span className="mono dim">{d.size}</span>
                    {d.checksum ? (
                      <a className="mono dim" href={downloadUrl(`${d.file}.sha256`)}>
                        SHA-256
                      </a>
                    ) : null}
                  </div>
                  <a className="btn btn-primary dl-btn" href={downloadUrl(d.file)} download>
                    <DownloadIcon />
                    Download
                  </a>
                </div>
              ))}
            </div>
            <p className="note">
              You need a Microsoft account that owns Java Edition. Falcon contains no Minecraft assets or code; everything it draws comes from the copy of the game on your PC.
            </p>
          </div>
        </div>
      </div>
    </section>
  );
}
