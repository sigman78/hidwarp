//! Shared framing vectors (proto/vectors.txt), also checked by the C core and the Python
//! reference implementation.

use hidwarp::proto::{self, Deframer};

fn unhex(s: &str) -> Vec<u8> {
    (0..s.len()).step_by(2).map(|i| u8::from_str_radix(&s[i..i + 2], 16).unwrap()).collect()
}

#[test]
fn crc_check_value() {
    assert_eq!(proto::crc16(b"123456789"), 0x29B1);
}

#[test]
fn shared_vectors() {
    let path = concat!(env!("CARGO_MANIFEST_DIR"), "/../proto/vectors.txt");
    let text = std::fs::read_to_string(path).expect("read vectors");
    let mut n = 0;
    for line in text.lines().filter(|l| !l.starts_with('#') && !l.trim().is_empty()) {
        let mut it = line.split_whitespace();
        let (name, body, wire) = (it.next().unwrap(), unhex(it.next().unwrap()), unhex(it.next().unwrap()));
        let enc = proto::encode_frame(body[0], body[1], &body[2..]);
        assert_eq!(enc, wire, "encode {name}");
        let mut got = vec![];
        Deframer::new().feed(&wire, |f| got.push(f));
        assert_eq!(got.len(), 1, "decode {name}");
        assert_eq!((got[0].ty, got[0].seq, &got[0].payload[..]), (body[0], body[1], &body[2..]), "{name}");
        n += 1;
    }
    assert!(n >= 10);
}

#[test]
fn cobs_roundtrip_and_malformed() {
    for len in [0usize, 1, 253, 254, 255, 600] {
        for fill in [0u8, 1, 0xFF] {
            let d = vec![fill; len];
            let e = proto::cobs_encode(&d);
            assert!(!e.contains(&0));
            assert_eq!(proto::cobs_decode(&e).unwrap(), d);
        }
    }
    assert!(proto::cobs_decode(&[3, 1, 0]).is_none());
    assert!(proto::cobs_decode(&[5, 1, 2]).is_none());
}

#[test]
fn deframer_resyncs_after_garbage() {
    let f1 = proto::encode_frame(0x82, 7, &[1, 0, 2]);
    let mut stream = b"ESP-ROM:esp32c6 boot noise\r\n".to_vec();
    stream.push(0);
    stream.extend_from_slice(&f1);
    let mut bad = f1.clone();
    bad[2] ^= 0x10;
    stream.extend_from_slice(&bad);
    stream.extend_from_slice(&f1);
    let mut d = Deframer::new();
    let mut got = vec![];
    for chunk in stream.chunks(3) {
        d.feed(chunk, |f| got.push(f));
    }
    assert_eq!(got.len(), 2);
    assert_eq!(got[0].payload, vec![1, 0, 2]);
    assert_eq!(d.errors, 2); // garbage + corrupted frame
}
