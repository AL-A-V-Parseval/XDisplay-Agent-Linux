//! Opt-in single-contact mouse compatibility. No privileged input helper.
use crate::process::{Stop, reap};
use anyhow::{Context, Result, ensure};
use std::{path::Path, process::Stdio, time::Duration};
use tokio::{
    io::{AsyncReadExt, AsyncWriteExt},
    process::Command,
    sync::mpsc,
    time::timeout,
};

#[derive(Default)]
struct Contact {
    held: bool,
}
impl Contact {
    fn command(&mut self, [kind, a, b]: [u32; 3], (w, h): (u32, u32)) -> Option<String> {
        if kind == 6 && self.held {
            self.held = false;
            return Some(format!("u 0 0 {w} {h}\n")); // Release even if the reported position is stale.
        }
        let (x, y) = (a as i16 as i32, b as i16 as i32);
        if x < 0 || y < 0 || x as u32 >= w || y as u32 >= h {
            return None;
        }
        let op = match (kind, self.held) {
            (5, false) => {
                self.held = true;
                'D'
            }
            (10, true) => 'M',
            _ => return None,
        };
        Some(format!("{op} {x} {y} {w} {h}\n"))
    }
}

pub(crate) async fn forward(
    root: &Path,
    device: &str,
    connector: u32,
    size: (u32, u32),
    input: mpsc::Receiver<[u32; 3]>,
    enabled: &std::sync::atomic::AtomicBool,
    stop: &Stop,
) -> Result<()> {
    let name = crate::output::pointer_output(root, device, connector, stop).await?;
    stop.check()?;
    let mut child = Command::new(root.join("virtual-pointer"))
        .arg(name)
        .stdin(Stdio::piped())
        .stdout(Stdio::piped())
        .stderr(Stdio::null())
        .kill_on_drop(true)
        .spawn()
        .context("无法启动普通用户虚拟指针助手")?;
    let result = async {
        let mut stdin = child.stdin.take().context("missing pointer input")?;
        let mut stdout = child.stdout.take().context("missing pointer output")?;
        let ready = format!("READY {} {}\n", size.0, size.1);
        let mut reply = vec![0; ready.len()];
        timeout(Duration::from_secs(2), stdout.read_exact(&mut reply)).await??;
        ensure!(reply == ready.as_bytes(), "虚拟指针与 VKMS 画布尺寸不一致");
        stop.check()?;
        enabled.store(true, std::sync::atomic::Ordering::Release);
        crate::emit(serde_json::json!({"event":"input_ready","mode":"single-point"}));
        pump(&mut stdin, &mut stdout, size, input, stop).await
    }
    .await;
    reap(&mut child).await.context("虚拟指针助手未退出")?;
    result
}

async fn pump(
    stdin: &mut (impl tokio::io::AsyncWrite + Unpin),
    stdout: &mut (impl tokio::io::AsyncRead + Unpin),
    size: (u32, u32),
    mut input: mpsc::Receiver<[u32; 3]>,
    stop: &Stop,
) -> Result<()> {
    let mut touch = Contact::default();
    loop {
        let event = tokio::select! { biased;
            _ = stop.wait() => return Ok(()),
            event = input.recv() => event,
        };
        let Some(event) = event else {
            return Ok(());
        };
        stop.check()?;
        if let Some(command) = touch.command(event, size) {
            timeout(Duration::from_millis(500), async {
                stdin.write_all(command.as_bytes()).await?;
                let mut ack = [0; 3];
                stdout.read_exact(&mut ack).await?;
                ensure!(&ack == b"OK\n", "虚拟指针响应异常");
                Ok::<_, anyhow::Error>(())
            })
            .await??;
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[tokio::test]
    async fn forwarding_sends_only_left_drag_commands() {
        let (worker, mut fixture) = tokio::io::duplex(256);
        let (mut reader, mut writer) = tokio::io::split(worker);
        let (tx, rx) = mpsc::channel(8);
        for event in [[5, 1, 2], [8, 8, 8], [10, 3, 4], [6, 65535, 0]] {
            tx.send(event).await.unwrap();
        }
        drop(tx);
        let stop = Stop::default();
        let (_, ()) = tokio::join!(
            async {
                pump(&mut writer, &mut reader, (64, 32), rx, &stop)
                    .await
                    .unwrap();
            },
            async {
                for expected in [b"D 1 2 64 32\n", b"M 3 4 64 32\n", b"u 0 0 64 32\n"] {
                    let mut data = [0; 12];
                    timeout(
                        Duration::from_secs(1),
                        fixture.read_exact(&mut data[..expected.len()]),
                    )
                    .await
                    .unwrap()
                    .unwrap();
                    assert_eq!(&data[..expected.len()], expected);
                    fixture.write_all(b"OK\n").await.unwrap();
                }
            }
        );
    }

    #[tokio::test]
    async fn stopped_forwarder_drops_queued_press() {
        let (worker, mut fixture) = tokio::io::duplex(256);
        let (mut reader, mut writer) = tokio::io::split(worker);
        let (tx, rx) = mpsc::channel(1);
        tx.send([5, 1, 2]).await.unwrap();
        let stop = Stop::default();
        stop.request();
        pump(&mut writer, &mut reader, (64, 32), rx, &stop)
            .await
            .unwrap();
        drop((writer, reader));
        assert_eq!(fixture.read(&mut [0]).await.unwrap(), 0);
    }

    #[test]
    fn one_contact_only_with_bounded_motion_and_position_independent_release() {
        let mut c = Contact::default();
        let size = (100, 100);
        for input in [
            [10, 4, 5],
            [6, 4, 5],
            [5, 100, 0],
            [5, 65535, 5],
            [8, 4, 5],
            [16, 1, 2],
        ] {
            assert_eq!(c.command(input, size), None);
        }
        assert_eq!(
            c.command([5, 0, 5], size).as_deref(),
            Some("D 0 5 100 100\n")
        );
        assert_eq!(c.command([5, 4, 5], size), None);
        assert_eq!(
            c.command([10, 20, 30], size).as_deref(),
            Some("M 20 30 100 100\n")
        );
        assert_eq!(c.command([10, 120, 30], size), None);
        assert_eq!(
            c.command([6, u32::MAX, 0], size).as_deref(),
            Some("u 0 0 100 100\n")
        );
        assert_eq!(c.command([6, 0, 0], size), None);
    }
}
