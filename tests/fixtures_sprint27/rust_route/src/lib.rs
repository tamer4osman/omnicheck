//! The routing-pin corpus: the crate uses no third-party crate, so
//! the declared serde dependency is unused and OC012 must fire from
//! the rust pack (the crates -> rust manifest-owner route).

pub fn add(a: u32, b: u32) -> u32 {
    a + b
}
