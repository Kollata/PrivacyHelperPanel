import { createApp } from 'vue';
import './styles/m3-expressive.css';
import App from './App.vue';
import TrayPanel from './TrayPanel.vue';

const isTray = window.location.hash.startsWith('#/tray');
createApp(isTray ? TrayPanel : App).mount('#app');