import React from 'react'
import Layout from '@theme/Layout'
import home from './home.html?raw'
import './home.css'

// The page is plain HTML, so its one button is answered here.
async function copy(event) {
  const button = event.target.closest('[data-copy]')
  if (!button) return
  try {
    await navigator.clipboard.writeText(button.dataset.copy)
    button.textContent = 'copied'
  } catch {
    button.textContent = 'select it'
  }
  setTimeout(() => { button.textContent = 'copy' }, 1600)
}

export default function Home() {
  return (
    <Layout
      title="An Express-style HTTP framework for Blood"
      description="Akhal is an Express-style HTTP framework for Blood: routes, middleware and
        context over io_uring, with HTTP/2, HTTP/3, WebSocket, gRPC and TLS 1.3."
    >
      <div className="home" onClick={copy} dangerouslySetInnerHTML={{ __html: home }} />
    </Layout>
  )
}
