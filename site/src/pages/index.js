import React from 'react'
import Layout from '@theme/Layout'
import home from './home.html?raw'
import './home.css'

export default function Home() {
  return (
    <Layout
      title="An Express-style HTTP framework for Blood"
      description="Akhal is an Express-style HTTP framework for Blood: routes, middleware and
        context over io_uring, with HTTP/2, HTTP/3, WebSocket, gRPC and TLS 1.3."
    >
      <div className="home" dangerouslySetInnerHTML={{ __html: home }} />
    </Layout>
  )
}
