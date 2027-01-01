import { createRoot } from 'react-dom/client';
import App from './App';
import { connect } from './bridge';
import './styles.css';

// (a file dropped beside the place for it must not take the page away)
window.addEventListener('dragover', (event) => event.preventDefault());
window.addEventListener('drop', (event) => event.preventDefault());

createRoot(document.getElementById('root')!).render(<App />);
void connect();
