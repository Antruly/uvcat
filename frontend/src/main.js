import { createApp } from 'vue'
import './styles.css'
import App from './App.vue'
import { toast } from './store'
import { startGating, refresh, setNotifier } from './perm'

createApp(App).mount('#app')
setNotifier(toast)
startGating()
refresh()
