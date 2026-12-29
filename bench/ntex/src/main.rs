// Same endpoints as bench/akhal. Set PORT and WORKERS.
#[global_allocator]
static ALLOC: mimalloc::MiMalloc = mimalloc::MiMalloc;

use ntex::{util::Bytes, web};
use serde::{Deserialize, Serialize};

#[derive(Deserialize)]
struct Pair { a: i64, b: i64 }

#[derive(Serialize)]
struct Item { id: u64, name: String, price: u64, active: bool, tags: Vec<String> }

#[derive(Serialize)]
struct Items { items: Vec<Item>, count: u64 }

async fn get_sum(q: web::types::Query<Pair>) -> web::HttpResponse {
    web::HttpResponse::Ok().content_type("text/plain").body((q.a + q.b).to_string())
}

async fn post_sum(q: web::types::Query<Pair>, body: Bytes) -> web::HttpResponse {
    match std::str::from_utf8(&body).ok().and_then(|s| s.parse::<i64>().ok()) {
        Some(n) => web::HttpResponse::Ok().content_type("text/plain").body((q.a + q.b + n).to_string()),
        None => web::HttpResponse::BadRequest().body("bad number\n"),
    }
}

async fn items(count: web::types::Path<u64>) -> web::HttpResponse {
    let count = (*count).min(100);
    let items = (0..count)
        .map(|i| Item { id: i, name: format!("item {i}"), price: i * 3, active: i % 2 == 0, tags: vec!["red".into(), "fast".into()] })
        .collect();
    web::HttpResponse::Ok().json(&Items { items, count })
}

#[ntex::main]
async fn main() -> std::io::Result<()> {
    let env = |n: &str| std::env::var(n).unwrap_or_default().parse::<usize>().unwrap_or(0);
    web::server(async |_| {
        web::App::new()
            .middleware(web::middleware::DefaultHeaders::new().header("Server", "bench"))
            .route("/baseline11", web::get().to(get_sum))
            .route("/baseline11", web::post().to(post_sum))
            .route("/json/{count}", web::get().to(items))
    })
    .workers(env("WORKERS").max(1))
    .bind(("0.0.0.0", env("PORT") as u16), ntex::SharedCfg::new("bench"))?
    .run()
    .await
}
